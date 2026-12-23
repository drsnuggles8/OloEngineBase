#pragma once

// Per-process resident-set ceiling for OloEngine-Tests.
//
// ctest runs every gtest case as its own process (gtest_discover_tests), so the
// memory a single case takes IS the memory of a process. On the self-hosted
// Linux runners that process shares a 14 GiB cgroup with a sibling (ctest
// --parallel 2) and with the runner itself; a case that grows past that is
// killed by the kernel's OOM killer with no test name, no message and, when
// systemd-oomd takes the whole user slice with it, no runner either. That is
// how six BC6HGpuEncoder cases -- whose compute shader took Mesa's AMD
// compiler 14 GB to build -- read as "Subprocess killed" for a week.
//
// The watchdog turns that into a test failure with a name attached: a thread
// polls the process's resident set and, past the ceiling, prints which test
// was running and exits with kMemoryCeilingExitCode. The default ceiling
// (TestOptions::RssCeilingMb, --olo-rss-ceiling-mb) is set from that CI
// arithmetic: two processes under 14 GiB with room left for the runner.
//
// Resident set, not virtual size: a sanitizer build reserves terabytes of
// shadow address space it never touches, so RLIMIT_AS / RLIMIT_DATA cannot
// express this bound, and Linux does not enforce RLIMIT_RSS at all.

#include "OloEngine/Core/Base.h"

#include <optional>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    // Exit code of a process the watchdog stopped. Distinct from gtest's 1 and
    // from the sanitizers' exit codes, so a ctest log or a grep can tell "went
    // over the ceiling" from "failed" and from "sanitizer report".
    inline constexpr int kMemoryCeilingExitCode = 77;

    // The process's current resident set, in bytes (0 when the platform cannot say).
    [[nodiscard]] u64 CurrentResidentBytes();

    // What ReleaseFreeHeap saw in the C heap before it released the free part.
    struct HeapRelease
    {
        bool Supported = false;       // released: false off glibc, and under a sanitizer that owns the heap
        std::optional<u64> UsedBytes; // bytes in live allocations, mmapped blocks included
        std::optional<u64> FreeBytes; // freed bytes the allocator still held
    };

    // Returns the C heap's freed-but-held pages to the OS (glibc's malloc_trim)
    // and reports what the heap held just before. glibc keeps freed memory in
    // its per-thread arenas, so a single process running thousands of cases
    // carries every earlier case's high-water mark as resident set (#1649).
    // The listener calls it after every test. On Windows it releases nothing
    // (the process heap decommits freed blocks itself) and reports the CRT
    // heap's live and committed-free bytes (HeapSummary), so a report can tell
    // a test that kept heap allocations from one whose growth is elsewhere
    // (#2108); elsewhere it is a no-op.
    HeapRelease ReleaseFreeHeap();

    // Starts the polling thread. Call once, from main. ceilingMb applies from
    // start-up on. A non-zero headroomMb replaces it when the first test starts
    // with this process's own resident set at that moment (its start-up peak if
    // that was higher) plus headroomMb, never above ceilingMb when that is set.
    // Both 0 starts nothing.
    void StartMemoryCeilingWatchdog(u64 ceilingMb, u64 headroomMb = 0);

    // Stops and joins the thread. main calls it before every return, so the watchdog
    // can never outlive the statics it reads. Safe to call when nothing was started.
    void StopMemoryCeilingWatchdog();

    // Records the running test's name so the watchdog's message can carry it, and
    // each finished test's resident set at its start and end and its peak during
    // it. A whole-suite process (the AMD nightly runs ~11k cases in one) crosses
    // the ceiling with whatever earlier tests left behind, so the message also
    // lists the finished tests that retained the most. Appends a gtest listener;
    // call after InitGoogleTest and before RUN_ALL_TESTS.
    void RegisterMemoryCeilingListener();

    // --olo-rss-report=<path>: also write one tab-separated row per finished test
    // (test, start_mb, end_mb, peak_mb, retained_mb, heap_used_mb, heap_free_mb,
    // released_mb, tracked_cpu_mb, tracked_gpu_mb, tracked_gpu_top). end_mb, and
    // so retained_mb, is taken after ReleaseFreeHeap; the heap columns are empty
    // where it reports nothing, released_mb where it releases nothing. The
    // tracked columns are what the renderer's memory tracker counts as resident,
    // live and retiring (#2108); tracked_gpu_top names the three owners holding
    // the most of it, each with its largest allocation names summed, a retiring
    // one marked "(retiring)" ("Owner:MB[name:MB/count]").
    // Growth the tracker does not see is untracked engine memory or the driver's. Each row is flushed,
    // so a process the watchdog stops keeps every row before it. Starts the polling thread even
    // with no ceiling, for the peaks. Call before StartMemoryCeilingWatchdog.
    // Returns false, having said why on stderr, when the file cannot be opened.
    // Meant for a single-process run: ctest's one process per case would have
    // every process rewrite the same file.
    [[nodiscard]] bool OpenResidentSetReport(const std::string& path);

    // One finished test's resident-set figures, in bytes.
    struct TestResidency
    {
        std::string Name;
        u64 StartBytes = 0;
        u64 EndBytes = 0;
        u64 PeakBytes = 0;
    };

    // The `count` finished tests with the largest retained growth (end minus
    // start), largest first; tests that released memory are never listed.
    [[nodiscard]] std::vector<TestResidency> LargestRetainers(const std::vector<TestResidency>& history, sizet count);
} // namespace OloEngine::Tests
