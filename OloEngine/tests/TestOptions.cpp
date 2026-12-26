#include "OloEnginePCH.h"
#include "TestOptions.h"
#include "OloEngine/Renderer/Support/RendererSupport.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        TestOptions s_Options;

        [[noreturn]] void Fail(std::string_view message, std::string_view arg)
        {
            std::fprintf(stderr,
                         "OloEngine-Tests: %.*s: '%.*s'\n"
                         "Run with --olo-help to list the available --olo-* flags.\n",
                         static_cast<int>(message.size()), message.data(),
                         static_cast<int>(arg.size()), arg.data());
            std::exit(2);
        }

        void PrintHelp()
        {
            std::puts(
                "OloEngine test options (in addition to gtest's own --gtest_* flags):\n"
                "  --olo-golden-rebase            overwrite golden images with this run's output\n"
                "  --olo-golden-vendor=<name>     GPU vendor whose golden set to compare against\n"
                "  --olo-perf-rebase              overwrite this machine's perf baseline\n"
                "  --olo-perf-strict              fail on a perf regression instead of warning\n"
                "  --olo-perf-machine=<name>      perf baseline key, overriding the hostname\n"
                "  --olo-strict-renderer-state    fail a test that leaks process-global renderer\n"
                "                                 configuration (it is restored either way)\n"
                "  --olo-bench-assert             make micro-benchmarks assert their budgets\n"
                "  --olo-soundgraph-perf          run the SoundGraph throughput measurement\n"
                "  --olo-gl-backend=<egl|glfw|none|auto> force the context-creation path; `none` creates\n"
                "                                 no context, so every GPU-gated test skips (hosted parity);\n"
                "                                 `auto` is the default and may also be given explicitly\n"
                "  --olo-require-gpu              fail, rather than skip, a GPU-gated test when no GL 4.6\n"
                "                                 context could be created (a GPU job's own guard)\n"
                "  --olo-rhi=<opengl|vulkan>      the backend the scene suite runs on (default opengl); vulkan\n"
                "                                 renders RendererAttachedTest on a windowless VulkanContext\n"
                "                                 and refuses every GL-only test (#1556)\n"
                "  --olo-vulkan-capability-report[=<path>] print (or write) the Vulkan capability report\n"
                "                                 and exit; runs no tests (issue #1358)\n"
                "  --olo-require-renderer-preset=<name> fail if a required support-matrix row is unsupported\n"
                "  --olo-renderer-no-ray-queries  force that capability off for the preset negative control\n"
                "  --olo-keep-temp                leave per-test temp directories on disk\n"
                "  --olo-rss-ceiling-mb=<n>       stop the process with exit code 77 when its resident set\n"
                "                                 passes <n> MB, naming the running test (default 6144;\n"
                "                                 0 disables) -- a named failure instead of an OOM kill\n"
                "  --olo-rss-ceiling-headroom-mb=<n> from the first test on, lower that ceiling to <n> MB\n"
                "                                 above this process's own start-up (0, the default,\n"
                "                                 keeps the absolute ceiling throughout)\n"
                "  --olo-rss-report=<path>        write each test's start, end and peak resident set (MB)\n"
                "                                 as tab-separated rows; for single-process runs. On glibc\n"
                "                                 also the C heap's live and free MB and what was released\n"
                "                                 back after the test (end is taken after that release)\n"
                "  --olo-crash-dump-dir=<dir>     arm the crash reporter for the run: a crash gtest\n"
                "                                 cannot catch writes a minidump and a report there\n"
                "  --olo-video=<path>             an FFmpeg-decodable file for the decode tests\n"
                "  --olo-pathtracer-evidence      write the path-tracer reference images\n"
                "  --olo-mcp-attach-seconds=<n>   MCP discovery-file wait for the attach test\n"
                "  --olo-bake-shader-pack=<path>  bake a ShaderPack.osp to this path (headless)\n"
                "  --olo-capture-manifest=<path>  run the benchmark capture this manifest describes\n"
                "  --olo-capture-out=<dir>        override the capture's result directory (a relative\n"
                "                                 dir resolves against OloEditor/, the capture cwd)\n"
                "  --olo-film=<plan.json>         play and film a plan (scripts/film/film.py runs this, #2161)\n"
                "  --olo-film-out=<dir>           where the film's rows and pictures go (required with it)\n"
                "  --olo-film-dry-run             play and check the plan with rendering off and no GPU\n"
                "  --olo-state-machine-replay=<path> replay one renderer state-machine trace (#1349)\n"
                "  --olo-state-machine-seeds=<n,n,...> run these generator seeds instead of the smoke seeds\n"
                "  --olo-state-machine-length=<n> operations per generated trace (default 12)\n"
                "  --olo-state-machine-minimize-budget=<n> replays a failure's minimisation may spend\n"
                "                                 (default 24; 0 disables minimisation)\n"
                "  --olo-cross-path-export=<dir>  write the cross-path matrix rows' scenes + manifest for the\n"
                "                                 live Vulkan replay (scripts/cross-path-matrix-live.py, #1347)\n"
                "  --olo-lifecycle-soak-cycles=<n> lifecycle soak cycles after warm-up (2..100000, default 2, #1796)\n"
                "  --olo-lifecycle-soak-warmup=<n> lifecycle soak warm-up cycles (0..100000, default 1)\n"
                "  --olo-lifecycle-soak-report=<path> write the soak's replay data as JSON\n"
                "  --olo-lifecycle-soak-control-out=<path> write scene A's settled frame (fresh-process control)\n"
                "  --olo-lifecycle-soak-control-in=<path> compare A after the soak against that frame\n");
        }

        // Returns the value of `--name=value`, or nullopt when `arg` is not that flag.
        std::optional<std::string_view> ValueOf(std::string_view arg, std::string_view name)
        {
            if (!arg.starts_with(name))
            {
                return std::nullopt;
            }
            std::string_view rest = arg.substr(name.size());
            if (rest.empty() || rest.front() != '=')
            {
                return std::nullopt;
            }
            return rest.substr(1);
        }

        // `--olo-golden-vendor` and `--olo-perf-machine` both become a PATH
        // COMPONENT at their use sites — `assets/tests/{golden,visual}/<vendor>/`
        // (GoldenImageTests.cpp, AtmosphereVisualEvidenceTest.cpp) and
        // `perf_history/<machine>.tsv` (PerfRegressionTests.cpp) — and two of
        // those three sites concatenate the value with no checking at all. That
        // matters because `--olo-golden-rebase` WRITES to the composed path, so
        // a value containing a separator would create directories and drop PNGs
        // outside the asset tree.
        //
        // Only AtmosphereVisualEvidenceTest validated, and its comment claims to
        // "mirror GoldenImageTests::GoldenBaselineDir" — which is precisely the
        // hardening that never made it back to the mirror it names. Validating
        // the VALUE once, here, is what stops that drift recurring: a third
        // consumer added later is covered without knowing this rule exists.
        //
        // A whitelist rather than a separator blacklist, because the blacklist
        // has to enumerate every way a platform can spell "rooted" — on Windows
        // a drive-relative `C:vendor` contains no separator at all yet
        // fs::path treats it as rooted, so `base /= value` silently discards
        // `base`. Vendor and machine tags are short identifiers (`amd`,
        // `llvmpipe`, `ci-llvmpipe-windows`), so the whitelist costs nothing.
        void RequirePlainPathComponent(std::string_view value, std::string_view arg)
        {
            const bool plain = !value.empty() && value != "." && value != ".." &&
                               std::ranges::all_of(value,
                                                   [](char c)
                                                   {
                                                       return (c >= 'a' && c <= 'z') ||
                                                              (c >= 'A' && c <= 'Z') ||
                                                              (c >= '0' && c <= '9') ||
                                                              c == '-' || c == '_' || c == '.';
                                                   });
            if (!plain)
            {
                Fail("value must be a single plain path component "
                     "(letters, digits, '-', '_', '.'; not '.' or '..')",
                     arg);
            }
        }
    } // namespace

    void ParseTestOptions(int& argc, char** argv)
    {
        std::vector<char*> kept;
        kept.reserve(static_cast<sizet>(argc));

        for (int i = 0; i < argc; ++i)
        {
            const std::string_view arg(argv[i]);
            // Anything that is not ours passes through untouched — gtest's own
            // flags, the binary name, and any positional argument.
            if (i == 0 || !arg.starts_with("--olo-"))
            {
                // gtest re-launches this binary with the parent's whole command
                // line for a death test on Windows (and for threadsafe-style ones
                // everywhere), so the child sees the parent's --olo-* flags too.
                if (arg.starts_with("--gtest_internal_run_death_test"))
                {
                    s_Options.IsDeathTestChild = true;
                }
                kept.push_back(argv[i]);
                continue;
            }

            if (arg == "--olo-help")
            {
                PrintHelp();
                std::exit(0);
            }
            else if (arg == "--olo-golden-rebase")
            {
                s_Options.GoldenRebase = true;
            }
            else if (arg == "--olo-perf-rebase")
            {
                s_Options.PerfRebase = true;
            }
            else if (arg == "--olo-vegetation-experiment")
            {
                s_Options.VegetationExperiment = true;
            }
            else if (arg == "--olo-perf-strict")
            {
                s_Options.PerfStrict = true;
            }
            else if (arg == "--olo-strict-renderer-state")
            {
                s_Options.StrictRendererState = true;
            }
            else if (arg == "--olo-bench-assert")
            {
                s_Options.BenchAssert = true;
            }
            else if (arg == "--olo-soundgraph-perf")
            {
                s_Options.SoundGraphPerf = true;
            }
            else if (arg == "--olo-keep-temp")
            {
                s_Options.KeepTemp = true;
            }
            else if (arg == "--olo-pathtracer-evidence")
            {
                s_Options.PathTracerEvidence = true;
            }
            else if (const auto v = ValueOf(arg, "--olo-golden-vendor"))
            {
                RequirePlainPathComponent(*v, arg);
                s_Options.GoldenVendor = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-perf-machine"))
            {
                RequirePlainPathComponent(*v, arg);
                s_Options.PerfMachine = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-gl-backend"))
            {
                // Validated here, not at the use site. RenderPropertyTest.cpp
                // used to read any spelling and fall back to auto-detection,
                // which on a machine WITH a GPU means a typo'd `--olo-gl-backend=nnoe`
                // quietly runs every GL-gated test the caller meant to skip
                // -- the exact silent-switch these flags exist to prevent.
                if (*v == "egl")
                    s_Options.GlBackend = GlBackend::Egl;
                else if (*v == "glfw")
                    s_Options.GlBackend = GlBackend::Glfw;
                else if (*v == "none")
                    s_Options.GlBackend = GlBackend::None;
                else if (*v == "auto")
                    s_Options.GlBackend = GlBackend::Auto;
                else
                    Fail("--olo-gl-backend must be one of egl, glfw, none, auto", arg);
            }
            else if (arg == "--olo-require-gpu")
            {
                s_Options.RequireGpu = true;
            }
            else if (arg == "--olo-require-vulkan")
            {
                s_Options.RequireVulkan = true;
            }
            else if (const auto v = ValueOf(arg, "--olo-rhi"))
            {
                if (*v == "opengl")
                    s_Options.Rhi = TestRhi::OpenGL;
                else if (*v == "vulkan")
                    s_Options.Rhi = TestRhi::Vulkan;
                else
                    Fail("--olo-rhi must be one of opengl, vulkan", arg);
            }
            else if (arg == "--olo-vulkan-capability-report")
            {
                s_Options.VulkanCapabilityReport = true;
            }
            else if (const auto v = ValueOf(arg, "--olo-vulkan-capability-report"))
            {
                s_Options.VulkanCapabilityReport = true;
                s_Options.VulkanCapabilityReportPath = std::string(*v);
            }
            else if (const auto v = ValueOf(arg, "--olo-require-renderer-preset"))
            {
                const bool known = std::ranges::any_of(OloEngine::RendererSupport::Presets,
                                                       [v](const auto& preset)
                                                       { return preset.Name == *v; });
                if (!known)
                    Fail("unknown renderer preset", arg);
                s_Options.RequiredRendererPreset = *v;
            }
            else if (arg == "--olo-renderer-no-ray-queries")
            {
                s_Options.RendererNoRayQueries = true;
            }
            else if (const auto v = ValueOf(arg, "--olo-video"))
            {
                s_Options.VideoPath = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-bake-shader-pack"))
            {
                s_Options.BakeShaderPackPath = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-film"))
            {
                if (v->empty())
                    Fail("--olo-film needs a plan file", arg);
                // Absolute now: the run changes to OloEditor/ before it reads it.
                s_Options.FilmPlan = std::filesystem::absolute(std::filesystem::path(std::string(*v))).string();
            }
            else if (const auto v = ValueOf(arg, "--olo-film-out"))
            {
                if (v->empty())
                    Fail("--olo-film-out needs a directory", arg);
                s_Options.FilmOut = std::filesystem::absolute(std::filesystem::path(std::string(*v))).string();
            }
            else if (arg == "--olo-film-dry-run")
            {
                s_Options.FilmDryRun = true;
            }
            else if (const auto v = ValueOf(arg, "--olo-capture-manifest"))
            {
                s_Options.CaptureManifestPath = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-capture-out"))
            {
                s_Options.CaptureOutDir = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-rss-ceiling-mb"))
            {
                u32 parsed = 0;
                const char* begin = v->data();
                const char* end = begin + v->size();
                if (const auto [ptr, ec] = std::from_chars(begin, end, parsed); ec != std::errc{} || ptr != end)
                {
                    Fail("--olo-rss-ceiling-mb needs a non-negative integer (MB; 0 disables)", arg);
                }
                s_Options.RssCeilingMb = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-rss-ceiling-headroom-mb"))
            {
                u32 parsed = 0;
                const char* begin = v->data();
                const char* end = begin + v->size();
                if (const auto [ptr, ec] = std::from_chars(begin, end, parsed); ec != std::errc{} || ptr != end)
                {
                    Fail("--olo-rss-ceiling-headroom-mb needs a non-negative integer (MB; 0 disables)", arg);
                }
                s_Options.RssCeilingHeadroomMb = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-rss-report"))
            {
                if (v->empty())
                {
                    Fail("--olo-rss-report needs a file path", arg);
                }
                s_Options.RssReportPath = std::string(*v);
            }
            else if (const auto v = ValueOf(arg, "--olo-crash-dump-dir"))
            {
                if (v->empty())
                {
                    Fail("--olo-crash-dump-dir needs a directory", arg);
                }
                s_Options.CrashDumpDir = std::string(*v);
            }
            else if (const auto v = ValueOf(arg, "--olo-lifecycle-soak-cycles"))
            {
                u32 parsed = 0;
                if (const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), parsed);
                    ec != std::errc{} || ptr != v->data() + v->size() || parsed < 2u || parsed > 100000u)
                {
                    // One measured cycle makes the growth verdict compare a sample with itself.
                    Fail("--olo-lifecycle-soak-cycles needs an integer from 2 to 100000", arg);
                }
                s_Options.LifecycleSoakCycles = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-lifecycle-soak-warmup"))
            {
                u32 parsed = 0;
                if (const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), parsed);
                    ec != std::errc{} || ptr != v->data() + v->size() || parsed > 100000u)
                {
                    Fail("--olo-lifecycle-soak-warmup needs an integer from 0 to 100000", arg);
                }
                s_Options.LifecycleSoakWarmUp = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-lifecycle-soak-report"))
            {
                if (v->empty())
                    Fail("--olo-lifecycle-soak-report needs a file path", arg);
                // Absolute now: the soak's fixture changes the working
                // directory (editor root, staged game) before it writes.
                s_Options.LifecycleSoakReport = std::filesystem::absolute(std::filesystem::path(std::string(*v))).string();
            }
            else if (const auto v = ValueOf(arg, "--olo-lifecycle-soak-control-out"))
            {
                if (v->empty())
                    Fail("--olo-lifecycle-soak-control-out needs a file path", arg);
                // Absolute now: the soak's fixture changes the working
                // directory (editor root, staged game) before it writes.
                s_Options.LifecycleSoakControlOut = std::filesystem::absolute(std::filesystem::path(std::string(*v))).string();
            }
            else if (const auto v = ValueOf(arg, "--olo-lifecycle-soak-control-in"))
            {
                if (v->empty())
                    Fail("--olo-lifecycle-soak-control-in needs a file path", arg);
                // Absolute now: the soak's fixture changes the working
                // directory (editor root, staged game) before it writes.
                s_Options.LifecycleSoakControlIn = std::filesystem::absolute(std::filesystem::path(std::string(*v))).string();
            }
            else if (const auto v = ValueOf(arg, "--olo-cross-path-export"))
            {
                s_Options.CrossPathExportDir = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-state-machine-replay"))
            {
                s_Options.StateMachineReplay = *v;
            }
            else if (const auto v = ValueOf(arg, "--olo-state-machine-seeds"))
            {
                s_Options.StateMachineSeeds.clear();
                std::string_view rest = *v;
                while (!rest.empty())
                {
                    const sizet comma = rest.find(',');
                    const std::string_view item = rest.substr(0, comma);
                    u64 seed = 0;
                    if (const auto [ptr, ec] = std::from_chars(item.data(), item.data() + item.size(), seed);
                        item.empty() || ec != std::errc{} || ptr != item.data() + item.size())
                    {
                        Fail("--olo-state-machine-seeds needs a comma-separated list of non-negative integers", arg);
                    }
                    s_Options.StateMachineSeeds.push_back(seed);
                    rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
                }
                if (s_Options.StateMachineSeeds.empty())
                    Fail("--olo-state-machine-seeds needs at least one seed", arg);
            }
            else if (const auto v = ValueOf(arg, "--olo-state-machine-length"))
            {
                u32 parsed = 0;
                if (const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), parsed);
                    ec != std::errc{} || ptr != v->data() + v->size() || parsed == 0u)
                {
                    Fail("--olo-state-machine-length needs a positive integer", arg);
                }
                s_Options.StateMachineLength = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-state-machine-minimize-budget"))
            {
                u32 parsed = 0;
                if (const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), parsed);
                    ec != std::errc{} || ptr != v->data() + v->size())
                {
                    Fail("--olo-state-machine-minimize-budget needs a non-negative integer", arg);
                }
                s_Options.StateMachineMinimizeBudget = parsed;
            }
            else if (const auto v = ValueOf(arg, "--olo-mcp-attach-seconds"))
            {
                i32 parsed = 0;
                const char* begin = v->data();
                const char* end = begin + v->size();
                if (const auto [ptr, ec] = std::from_chars(begin, end, parsed);
                    ec != std::errc{} || ptr != end || parsed < 0)
                {
                    Fail("--olo-mcp-attach-seconds needs a non-negative integer", arg);
                }
                s_Options.McpAttachSeconds = parsed;
            }
            else if (arg == "--olo-golden-vendor" || arg == "--olo-perf-machine" ||
                     arg == "--olo-gl-backend" || arg == "--olo-rhi" || arg == "--olo-video" ||
                     arg == "--olo-mcp-attach-seconds" || arg == "--olo-bake-shader-pack" ||
                     arg == "--olo-rss-ceiling-mb" || arg == "--olo-rss-ceiling-headroom-mb" ||
                     arg == "--olo-rss-report" || arg == "--olo-crash-dump-dir" ||
                     arg == "--olo-capture-manifest" || arg == "--olo-capture-out" ||
                     arg == "--olo-film" || arg == "--olo-film-out" ||
                     arg == "--olo-require-renderer-preset" || arg == "--olo-state-machine-replay" ||
                     arg == "--olo-state-machine-seeds" || arg == "--olo-state-machine-length" ||
                     arg == "--olo-state-machine-minimize-budget" || arg == "--olo-cross-path-export" ||
                     arg == "--olo-lifecycle-soak-cycles" || arg == "--olo-lifecycle-soak-warmup" ||
                     arg == "--olo-lifecycle-soak-report" || arg == "--olo-lifecycle-soak-control-out" ||
                     arg == "--olo-lifecycle-soak-control-in")
            {
                // The name is right but the `=value` is missing — say that,
                // rather than sending someone hunting for a typo.
                Fail("option needs a =value", arg);
            }
            else
            {
                // Deliberately fatal. A silently-ignored typo would reproduce
                // exactly the "why did nothing happen?" problem these flags
                // replace.
                Fail("unknown option", arg);
            }
        }

        // Both flags together have no sane meaning: one promises no context,
        // the other demands one, and whichever wins silently is wrong.
        if (s_Options.RequireGpu && s_Options.GlBackend == GlBackend::None)
        {
            Fail("--olo-require-gpu contradicts --olo-gl-backend=none", "--olo-require-gpu");
        }

        // Same contradiction on the other backend: `none` is the "this run
        // tests no GPU" switch and the Vulkan gate honours it, so requiring
        // Vulkan under it asks for a device the flag has already refused.
        if (s_Options.RequireVulkan && s_Options.GlBackend == GlBackend::None)
        {
            Fail("--olo-require-vulkan contradicts --olo-gl-backend=none", "--olo-require-vulkan");
        }

        // A Vulkan process makes no GL context, so demanding one is a run that
        // can only fail. (`--olo-gl-backend=none` with it is fine: the Vulkan
        // gate honours `none`, so every scene case skips, as on a hosted runner.)
        if (s_Options.Rhi == TestRhi::Vulkan && s_Options.RequireGpu)
        {
            Fail("--olo-require-gpu contradicts --olo-rhi=vulkan (use --olo-require-vulkan)", "--olo-require-gpu");
        }

        // Without it the film's files would land in OloEditor/ itself.
        if (!s_Options.FilmPlan.empty() && s_Options.FilmOut.empty())
            Fail("--olo-film needs --olo-film-out=<dir>", "--olo-film");
        if (s_Options.FilmPlan.empty() && (s_Options.FilmDryRun || !s_Options.FilmOut.empty()))
            Fail("--olo-film-out and --olo-film-dry-run belong to --olo-film=<plan.json>", "--olo-film");

        if (s_Options.RendererNoRayQueries && s_Options.RequiredRendererPreset.empty())
            Fail("--olo-renderer-no-ray-queries requires --olo-require-renderer-preset", "--olo-renderer-no-ray-queries");

        for (sizet i = 0; i < kept.size(); ++i)
        {
            argv[i] = kept[i];
        }
        argc = static_cast<int>(kept.size());
        argv[argc] = nullptr;
    }

    const TestOptions& Options()
    {
        return s_Options;
    }
} // namespace OloEngine::Tests
