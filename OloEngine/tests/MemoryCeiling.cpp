#include "OloEnginePCH.h"
#include "MemoryCeiling.h"

#include "OloEngine/Memory/PlatformMemory.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// A sanitizer that replaces malloc owns the heap; glibc's arenas then hold
// nothing, and its figures would describe a heap the process does not use.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer) || \
    __has_feature(leak_sanitizer) || __has_feature(hwaddress_sanitizer)
#define OLO_TESTS_SANITIZER_OWNS_HEAP 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_HWADDRESS__)
#define OLO_TESTS_SANITIZER_OWNS_HEAP 1
#endif

#if defined(__GLIBC__) && !defined(OLO_TESTS_SANITIZER_OWNS_HEAP)
#define OLO_TESTS_GLIBC_HEAP 1
#include <malloc.h>
#endif

#if defined(_WIN32) && !defined(OLO_TESTS_SANITIZER_OWNS_HEAP)
#define OLO_TESTS_WINDOWS_HEAP 1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace OloEngine::Tests
{
    namespace
    {
        // The running test's name, written by the gtest listener on the main
        // thread and read by the watchdog thread -- under a mutex rather than
        // through gtest's own current_test_info(), which is not written for
        // cross-thread reads and would be a TSan report in the one build where
        // this watchdog matters most.
        std::mutex s_RunningTestMutex;
        std::string s_RunningTest;

        // The ceiling the watchdog enforces, in bytes; 0 enforces nothing. Set
        // by StartMemoryCeilingWatchdog, and lowered once by the listener when
        // the first test starts if a headroom was asked for.
        std::atomic<u64> s_CeilingBytes{ 0 };

        // --olo-rss-ceiling-headroom-mb in bytes, applied when the first test
        // starts; 0 keeps the absolute ceiling. s_FirstTestStarted makes that
        // a one-shot.
        std::atomic<u64> s_HeadroomBytes{ 0 };
        std::atomic<bool> s_FirstTestStarted{ false };

        // The watchdog is OWNED, not detached: main stops and joins it before
        // returning, so it can never outlive the statics above and read them
        // mid-destruction (CodeRabbit on #1204).
        std::thread s_Watchdog;
        std::atomic<bool> s_StopRequested{ false };

        // The running test's resident set when it started, and the highest the
        // watchdog saw during it; reset by OnTestStart, read by OnTestEnd.
        std::atomic<u64> s_TestStartBytes{ 0 };
        std::atomic<u64> s_TestPeakBytes{ 0 };
        std::atomic<u64> s_FirstTestStartBytes{ 0 };

        // Every finished test's figures, appended on the main thread and read by
        // the watchdog only on its way out. A whole-suite run holds ~11k rows.
        std::mutex s_HistoryMutex;
        std::vector<TestResidency> s_History;

        // --olo-rss-report, opened before the watchdog starts and closed after it stops.
        std::FILE* s_Report = nullptr;

        constexpr u64 kBytesPerMb = 1024ull * 1024ull;

        long long ToMb(const u64 bytes)
        {
            return static_cast<long long>(bytes / kBytesPerMb);
        }

        long long SignedMb(const u64 from, const u64 to)
        {
            return ToMb(to) - ToMb(from);
        }

        void RaisePeak(const u64 resident)
        {
            u64 seen = s_TestPeakBytes.load(std::memory_order_relaxed);
            while (resident > seen && !s_TestPeakBytes.compare_exchange_weak(seen, resident, std::memory_order_relaxed))
            {
            }
        }

        // Formats an optional megabyte figure for the report: empty where the
        // platform cannot say, so a reader never mistakes "unknown" for 0.
        std::string OptionalMb(const std::optional<u64>& bytes)
        {
            return bytes ? std::to_string(ToMb(*bytes)) : std::string();
        }

        // The report's tracked_gpu_top column: the three owners holding the most
        // tracked GPU memory, live and retiring (the sum tracked_gpu_mb reports),
        // each with the three allocation names that make up most of it, summed by
        // name, a retiring one marked "(retiring)" ("Owner:MB[name:MB/count,...];...").
        // A test whose tracked_gpu_mb grows run after run names its holder here
        // (#2108: the forest case kept ~4 GB of tracked GPU memory per run, and a
        // column of live entries only named none of it). Each owner's total and
        // its names come from one read of its entries, so another thread booking
        // or releasing between two reads cannot pair one owner's total with
        // allocations it no longer holds.
        std::string TrackedGpuTop()
        {
            constexpr sizet kOwners = 3;
            constexpr sizet kNames = 3;
            struct OwnerHolding
            {
                std::string Owner;
                u64 Bytes = 0;
                std::vector<std::pair<std::string, std::pair<u64, u32>>> Names; // name -> (bytes, count)
            };
            const auto& tracker = RendererMemoryTracker::GetInstance();
            std::set<std::string> ownerNames;
            for (const MemoryOwnerRow& row : tracker.BuildReport().Owners)
                ownerNames.insert(row.Owner.ToStdString());
            std::vector<OwnerHolding> owners;
            for (const std::string& owner : ownerNames)
            {
                const auto entries = tracker.GetOwnerEntries(owner);
                if (!entries)
                    continue;
                OwnerHolding holding{ owner };
                std::map<std::string, std::pair<u64, u32>> byName;
                const auto add = [&](const TArray<RendererMemoryTracker::AllocationInfo>& list, const char* suffix)
                {
                    for (const RendererMemoryTracker::AllocationInfo& info : list)
                    {
                        if (!info.m_IsGPU || info.IsAlias())
                            continue;
                        holding.Bytes += info.m_Size;
                        auto& [nameBytes, count] = byName[info.m_Name.ToStdString() + suffix];
                        nameBytes += info.m_Size;
                        ++count;
                    }
                };
                add(entries->Live, "");
                add(entries->Retiring, " (retiring)");
                if (holding.Bytes == 0)
                    continue;
                holding.Names.assign(byName.begin(), byName.end());
                std::ranges::sort(holding.Names, [](const auto& a, const auto& b)
                                  { return a.second.first > b.second.first; });
                owners.push_back(std::move(holding));
            }
            std::ranges::sort(owners, [](const OwnerHolding& a, const OwnerHolding& b)
                              { return a.Bytes > b.Bytes; });
            const auto clean = [](std::string text)
            {
                std::ranges::replace_if(text, [](const char c)
                                        { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
                return text;
            };
            std::string column;
            for (sizet i = 0; i < owners.size() && i < kOwners; ++i)
            {
                const OwnerHolding& holding = owners[i];
                if (!column.empty())
                    column += ';';
                column += clean(holding.Owner) + ':' + std::to_string(ToMb(holding.Bytes)) + '[';
                for (sizet n = 0; n < holding.Names.size() && n < kNames; ++n)
                {
                    const auto& [name, held] = holding.Names[n];
                    if (n > 0)
                        column += ',';
                    column += clean(name) + ':' + std::to_string(ToMb(held.first)) + '/' + std::to_string(held.second);
                }
                column += ']';
            }
            return column;
        }

        // Start-up memory still arrives on background threads when the first test
        // starts: the same launch read anything from 140 to 472 MB there, and a
        // ceiling set on that slope stopped the child inside a test it had room
        // for. Waits until the resident set has stood still for half a second,
        // ten seconds at most.
        void WaitForStartUpToSettle()
        {
            constexpr auto kStep = std::chrono::milliseconds(50);
            constexpr u64 kStillBytes = 2 * kBytesPerMb;
            constexpr int kStillSteps = 10;
            u64 reference = CurrentResidentBytes();
            int still = 0;
            for (int step = 0; step < 200 && still < kStillSteps; ++step)
            {
                std::this_thread::sleep_for(kStep);
                const u64 now = CurrentResidentBytes();
                const u64 moved = now > reference ? now - reference : reference - now;
                still = moved <= kStillBytes ? still + 1 : 0;
                if (still == 0)
                    reference = now;
            }
        }

        class RunningTestNameListener final : public ::testing::EmptyTestEventListener
        {
            void OnTestStart(const ::testing::TestInfo& info) override
            {
                const u64 headroom = s_HeadroomBytes.load(std::memory_order_relaxed);
                const bool firstTest = !s_FirstTestStarted.exchange(true, std::memory_order_relaxed);
                const bool setsCeiling = firstTest && headroom != 0;
                // A report too: start-up memory would count as the first test's own.
                if (setsCeiling || (firstTest && s_Report != nullptr))
                    WaitForStartUpToSettle();

                const u64 resident = CurrentResidentBytes();
                s_TestStartBytes.store(resident, std::memory_order_relaxed);
                s_TestPeakBytes.store(resident, std::memory_order_relaxed);
                u64 unset = 0;
                s_FirstTestStartBytes.compare_exchange_strong(unset, resident, std::memory_order_relaxed);

                if (setsCeiling)
                {
                    // Start-up is measured in THIS process, not in whoever chose
                    // the headroom: two processes of the same binary on the same
                    // runner differ there by more than 128 MB under ASan.
                    const auto stats = FPlatformMemory::GetStats();
                    const u64 startup = std::max(stats.UsedPhysical, stats.PeakUsedPhysical);
                    const u64 absolute = s_CeilingBytes.load(std::memory_order_relaxed);
                    const u64 relative = startup + headroom;
                    s_CeilingBytes.store(absolute == 0 ? relative : std::min(absolute, relative),
                                         std::memory_order_relaxed);
                }
                const std::lock_guard<std::mutex> lock(s_RunningTestMutex);
                s_RunningTest = std::string(info.test_suite_name()) + "." + info.name();
            }
            void OnTestEnd(const ::testing::TestInfo& info) override
            {
                const u64 beforeRelease = CurrentResidentBytes();
                RaisePeak(beforeRelease);
                // Hand the freed heap back before the next test inherits it: the
                // end figure, and so every later start, is then what the test
                // really kept.
                const HeapRelease heap = ReleaseFreeHeap();
                const u64 end = CurrentResidentBytes();
                // The release normally lowers residency, but another thread can
                // allocate between the two readings; the row must never report
                // an end above its own peak.
                RaisePeak(end);
                TestResidency row{ std::string(info.test_suite_name()) + "." + info.name(),
                                   s_TestStartBytes.load(std::memory_order_relaxed), end,
                                   s_TestPeakBytes.load(std::memory_order_relaxed) };
                if (s_Report != nullptr)
                {
                    const std::optional<u64> released =
                        heap.Supported ? std::optional<u64>(beforeRelease > end ? beforeRelease - end : 0)
                                       : std::nullopt;
                    const auto& tracker = RendererMemoryTracker::GetInstance();
                    std::fprintf(s_Report, "%s\t%lld\t%lld\t%lld\t%lld\t%s\t%s\t%s\t%lld\t%lld\t%s\n", row.Name.c_str(),
                                 ToMb(row.StartBytes), ToMb(row.EndBytes), ToMb(row.PeakBytes),
                                 SignedMb(row.StartBytes, row.EndBytes), OptionalMb(heap.UsedBytes).c_str(),
                                 OptionalMb(heap.FreeBytes).c_str(), OptionalMb(released).c_str(),
                                 ToMb(tracker.GetCpuResidentBytes()), ToMb(tracker.GetGpuResidentBytes()),
                                 TrackedGpuTop().c_str());
                    std::fflush(s_Report);
                }
                {
                    const std::lock_guard<std::mutex> lock(s_HistoryMutex);
                    s_History.push_back(std::move(row));
                }
                const std::lock_guard<std::mutex> lock(s_RunningTestMutex);
                s_RunningTest.clear();
            }
        };

        // What the process carried into the test that crossed the ceiling. One
        // case alone rarely reaches 6 GiB; a whole-suite run reaches it on what
        // the cases before it kept, and the name of the last one says nothing
        // about those.
        void PrintRetainers(const u64 resident)
        {
            std::vector<TestResidency> history;
            {
                const std::lock_guard<std::mutex> lock(s_HistoryMutex);
                history = s_History;
            }
            const u64 first = s_FirstTestStartBytes.load(std::memory_order_relaxed);
            const u64 start = s_TestStartBytes.load(std::memory_order_relaxed);
            std::fprintf(stderr,
                         "Resident set when the first test started: %lld MB; when this test started: %lld MB "
                         "(%zu tests had finished); %+lld MB since.\n",
                         ToMb(first), ToMb(start), history.size(), SignedMb(start, resident));
            const std::vector<TestResidency> top = LargestRetainers(history, 15);
            if (top.empty())
            {
                return;
            }
            std::fprintf(stderr, "Finished tests that kept the most memory (end minus start, then peak):\n");
            for (const TestResidency& row : top)
            {
                std::fprintf(stderr, "  %+6lld MB  peak %6lld MB  %s\n", SignedMb(row.StartBytes, row.EndBytes),
                             ToMb(row.PeakBytes), row.Name.c_str());
            }
        }

        std::string RunningTestName()
        {
            const std::lock_guard<std::mutex> lock(s_RunningTestMutex);
            return s_RunningTest.empty() ? std::string("(no test running -- process start-up or shutdown)")
                                         : s_RunningTest;
        }

        constexpr auto kPollInterval = std::chrono::milliseconds(100);
    } // namespace

    u64 CurrentResidentBytes()
    {
        return FPlatformMemory::GetStats().UsedPhysical;
    }

    HeapRelease ReleaseFreeHeap()
    {
        HeapRelease result;
#if defined(OLO_TESTS_GLIBC_HEAP)
#if __GLIBC_PREREQ(2, 33)
        const struct mallinfo2 info = ::mallinfo2();
        result.UsedBytes = static_cast<u64>(info.uordblks) + static_cast<u64>(info.hblkhd);
        result.FreeBytes = static_cast<u64>(info.fordblks);
#endif
        result.Supported = true;
        ::malloc_trim(0);
#elif defined(OLO_TESTS_WINDOWS_HEAP)
        // The UCRT allocates from the process heap. Reported, not released:
        // the heap decommits freed blocks past its own threshold.
        HEAP_SUMMARY summary{};
        summary.cb = sizeof(summary);
        if (::HeapSummary(::GetProcessHeap(), 0, &summary))
        {
            result.UsedBytes = static_cast<u64>(summary.cbAllocated);
            result.FreeBytes = summary.cbCommitted > summary.cbAllocated
                                   ? static_cast<u64>(summary.cbCommitted - summary.cbAllocated)
                                   : 0u;
        }
#endif
        return result;
    }

    void RegisterMemoryCeilingListener()
    {
        ::testing::UnitTest::GetInstance()->listeners().Append(new RunningTestNameListener());
    }

    std::vector<TestResidency> LargestRetainers(const std::vector<TestResidency>& history, const sizet count)
    {
        std::vector<TestResidency> grew;
        for (const TestResidency& row : history)
        {
            if (row.EndBytes > row.StartBytes)
            {
                grew.push_back(row);
            }
        }
        const auto byRetained = [](const TestResidency& a, const TestResidency& b)
        { return a.EndBytes - a.StartBytes > b.EndBytes - b.StartBytes; };
        const sizet keep = std::min(count, grew.size());
        std::partial_sort(grew.begin(), grew.begin() + static_cast<std::ptrdiff_t>(keep), grew.end(), byRetained);
        grew.resize(keep);
        return grew;
    }

    bool OpenResidentSetReport(const std::string& path)
    {
        if (path.empty())
        {
            return true;
        }
        s_Report = std::fopen(path.c_str(), "w");
        if (s_Report == nullptr)
        {
            std::fprintf(stderr, "OloEngine-Tests: --olo-rss-report: cannot open '%s' for writing.\n", path.c_str());
            return false;
        }
        std::fprintf(s_Report, "test\tstart_mb\tend_mb\tpeak_mb\tretained_mb\theap_used_mb\theap_free_mb\treleased_mb\t"
                               "tracked_cpu_mb\ttracked_gpu_mb\ttracked_gpu_top\n");
        std::fflush(s_Report);
        return true;
    }

    void StartMemoryCeilingWatchdog(const u64 ceilingMb, const u64 headroomMb)
    {
        if ((ceilingMb == 0 && headroomMb == 0 && s_Report == nullptr) || s_Watchdog.joinable())
        {
            return;
        }

        s_CeilingBytes.store(ceilingMb * 1024ull * 1024ull, std::memory_order_relaxed);
        s_HeadroomBytes.store(headroomMb * 1024ull * 1024ull, std::memory_order_relaxed);
        s_StopRequested.store(false, std::memory_order_release);
        s_Watchdog = std::thread(
            []
            {
                while (!s_StopRequested.load(std::memory_order_acquire))
                {
                    std::this_thread::sleep_for(kPollInterval);
                    const u64 ceilingBytes = s_CeilingBytes.load(std::memory_order_relaxed);
                    const u64 resident = CurrentResidentBytes();
                    RaisePeak(resident);
                    if (ceilingBytes == 0 || resident <= ceilingBytes)
                    {
                        continue;
                    }

                    const std::string test = RunningTestName();
                    std::fflush(stdout);
                    std::fprintf(stderr,
                                 "\nOloEngine-Tests: MEMORY CEILING EXCEEDED: resident set %llu MB is over the "
                                 "%llu MB per-process ceiling while running %s.\n"
                                 "Stopping this process (exit code %d) before the runner's OOM killer does. "
                                 "A test that needs this much memory is a defect in that test, not in the "
                                 "box; fix the growth, and raise or disable the ceiling with "
                                 "--olo-rss-ceiling-mb=<n> (0 disables) only when the footprint is legitimate.\n",
                                 static_cast<unsigned long long>(resident / (1024ull * 1024ull)),
                                 static_cast<unsigned long long>(ceilingBytes / (1024ull * 1024ull)), test.c_str(),
                                 kMemoryCeilingExitCode);
                    PrintRetainers(resident);
                    std::fflush(stderr);
                    // _Exit, not exit: no destructors, no atexit -- the process is
                    // over its budget and unwinding it could push it further.
                    std::_Exit(kMemoryCeilingExitCode);
                }
            });
    }

    void StopMemoryCeilingWatchdog()
    {
        if (s_Watchdog.joinable())
        {
            s_StopRequested.store(true, std::memory_order_release);
            s_Watchdog.join();
        }
        if (s_Report != nullptr)
        {
            std::fclose(s_Report);
            s_Report = nullptr;
        }
    }
} // namespace OloEngine::Tests
