#include "OloEnginePCH.h"
#include "OloEngine/Debug/CrashReporter.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"

#include <gtest/gtest.h>
#include "TestCrashDumps.h"
#include "TestTempDir.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace
{
    // Each test in this file installs / uninstalls the platform handlers so
    // a failure in one test can't leak its sigaction state into the next one
    // and turn an unrelated SIGSEGV into our "best-effort crash report" path.
    class CrashReporterTestFixture : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            // A run armed with --olo-crash-dump-dir holds the same reporter:
            // hand it to this case, and take it back in TearDown.
            OloEngine::Tests::CrashDumps::SuspendForTest();
            m_TempDir = OloEngine::Tests::TempDir();
            ASSERT_TRUE(std::filesystem::is_directory(m_TempDir))
                << "failed to create temp dir: " << m_TempDir.string();
        }

        void TearDown() override
        {
            // Unconditionally uninstall — Init may have run during the test, and a
            // half-installed state would leak into the next test in the binary.
            OloEngine::CrashReporter::Shutdown();
            std::error_code ec;
            std::filesystem::remove_all(m_TempDir, ec);
            OloEngine::Tests::CrashDumps::ResumeAfterTest();
        }

        std::filesystem::path m_TempDir;
    };

    std::string SlurpReport(const std::filesystem::path& dir)
    {
        for (const auto& entry : std::filesystem::directory_iterator(dir))
        {
            if (entry.path().extension() == ".txt")
            {
                std::ifstream f(entry.path());
                std::ostringstream ss;
                ss << f.rdbuf();
                return ss.str();
            }
        }
        return {};
    }
} // namespace

TEST_F(CrashReporterTestFixture, CollectSystemInfoIsNonEmpty)
{
    // CollectSystemInfo runs unconditionally on Init's first call. It must
    // return at minimum an OS-identifying line — never an empty string. This
    // guards both the Windows path (RtlGetVersion / GetNativeSystemInfo) and
    // the Linux path (/etc/os-release / uname / sysinfo).
    const std::string info = OloEngine::CrashReporterPlatform::CollectSystemInfo();
    EXPECT_FALSE(info.empty()) << "CollectSystemInfo returned an empty string";

    // First non-empty line should mention the OS family. Loose check — the
    // Linux path emits "Linux" or a distro PRETTY_NAME like "Ubuntu 24.04";
    // the Windows path emits "Windows".
    const bool hasOSMarker =
        info.find("OS:") != std::string::npos ||
        info.find("Windows") != std::string::npos ||
        info.find("Linux") != std::string::npos;
    EXPECT_TRUE(hasOSMarker) << "CollectSystemInfo missing OS marker: " << info;
}

TEST_F(CrashReporterTestFixture, ReportFatalErrorWritesReadableFile)
{
    // ReportFatalError is the synthetic-crash entry point: it writes a report
    // through the same WriteCrashReport pipeline that the signal/SEH handlers
    // use, but the process keeps running. This is the only safe way to drive
    // the report-writing path from a test — actually raising a signal would
    // either bring down the test binary or trigger ASan/UBSan.
    OloEngine::CrashReporter::Init(m_TempDir);
    OloEngine::CrashReporter::SetApplicationInfo("CrashReporterTest", "1.0-test");
    OloEngine::CrashReporter::SetHeadless(true); // never pop a message box from a test
    OloEngine::CrashReporter::SetGPUInfo("Test GPU (no driver)");

    const std::string kSentinel = "Synthetic-Error-Sentinel-3F7B2A1E";
    OloEngine::CrashReporter::ReportFatalError(kSentinel);

    // Exactly one .txt report should have been written into the temp dir.
    int reportCount = 0;
    std::filesystem::path reportPath;
    for (const auto& entry : std::filesystem::directory_iterator(m_TempDir))
    {
        if (entry.path().extension() == ".txt")
        {
            ++reportCount;
            reportPath = entry.path();
        }
    }
    ASSERT_EQ(reportCount, 1) << "expected exactly one crash report file in " << m_TempDir.string();

    const std::string content = SlurpReport(m_TempDir);
    EXPECT_NE(content.find("OloEngine Crash Report"), std::string::npos);
    EXPECT_NE(content.find("CrashReporterTest"), std::string::npos)
        << "report missing application name";
    EXPECT_NE(content.find("1.0-test"), std::string::npos)
        << "report missing application version";
    EXPECT_NE(content.find(kSentinel), std::string::npos)
        << "report missing the fatal-error sentinel";
    EXPECT_NE(content.find("Test GPU (no driver)"), std::string::npos)
        << "report missing GPU info";
    EXPECT_NE(content.find("--- System Info ---"), std::string::npos);
}

TEST_F(CrashReporterTestFixture, WriteMiniDumpReturnsFalseWithoutContext)
{
    // The minidump path is platform-specific: on Windows it expects an
    // EXCEPTION_POINTERS* in platformContext; on Linux it expects our
    // LinuxSignalContext struct. Neither path produces a usable dump when
    // handed a path to a directory that doesn't exist — both should fail
    // gracefully (return false) rather than crash.
    const auto bogusPath = m_TempDir / "does_not_exist_dir" / "out.dmp";
    EXPECT_FALSE(OloEngine::CrashReporterPlatform::WriteMiniDump(bogusPath, nullptr))
        << "WriteMiniDump should fail when the parent directory is missing";
}

TEST_F(CrashReporterTestFixture, EmitToDebugOutputDoesNotCrash)
{
    // Smoke test only — EmitToDebugOutput goes to OutputDebugStringA on Windows
    // (no observable side effect from a test) and stderr on Linux. We can't
    // assert on the output but we can ensure the call returns normally with
    // both empty and non-empty strings.
    OloEngine::CrashReporterPlatform::EmitToDebugOutput("");
    OloEngine::CrashReporterPlatform::EmitToDebugOutput("crash-reporter-test-line\n");
    SUCCEED();
}

TEST_F(CrashReporterTestFixture, InstallUninstallRoundTrips)
{
    // Multiple Init/Shutdown cycles must not leak handler state. The Linux
    // implementation keeps an std::array of PreviousAction entries and an
    // atomic flag; a second Init after a clean Shutdown should re-install
    // cleanly. A leak here would manifest as the second Init silently
    // failing to install handlers (which can't be observed without crashing
    // the process), so this test only proves the API is re-entrant.
    OloEngine::CrashReporter::Init(m_TempDir);
    OloEngine::CrashReporter::Shutdown();
    OloEngine::CrashReporter::Init(m_TempDir);
    OloEngine::CrashReporter::Shutdown();
    SUCCEED();
}

TEST_F(CrashReporterTestFixture, TestContextSurvivesSetApplicationInfoAndAppearsInReport)
{
    // A test that constructs an Application overwrites Application/Version via
    // SetApplicationInfo; the test identifier stays in its own Test: field so
    // an unhandled crash still names the running test.
    OloEngine::CrashReporter::Init(m_TempDir);
    OloEngine::CrashReporter::SetHeadless(true);
    OloEngine::CrashReporter::SetTestContext("SaveGameInTickLoadTest.LoadsInTick");
    OloEngine::CrashReporter::SetApplicationInfo("In-tick load test", "1.0-test");

    OloEngine::CrashReporter::ReportFatalError("TestContext-Sentinel-9A2C");

    const std::string content = SlurpReport(m_TempDir);
    EXPECT_NE(content.find("Application: In-tick load test"), std::string::npos)
        << "report missing application name";
    EXPECT_NE(content.find("Test:       SaveGameInTickLoadTest.LoadsInTick"), std::string::npos)
        << "report missing test identifier after SetApplicationInfo";
}

TEST_F(CrashReporterTestFixture, TestContextConcurrentUpdatesAreSafeForReaders)
{
    // A worker thread crashing calls WriteCrashReport while the main thread
    // advances OnTestStart / SuspendForTest / ResumeAfterTest. Verify that
    // concurrent publish and clear operations never expose a partial or
    // corrupted identifier to GetTestContext or WriteCrashReport, and that
    // clearing omits the Test: field.
    OloEngine::CrashReporter::Init(m_TempDir);
    OloEngine::CrashReporter::SetHeadless(true);

    constexpr std::string_view kPrefix = "ConcurrentSuite.Case_";
    constexpr std::string_view kSuffix = "_End";
    auto isValidPublishedContext = [&](const std::string& value) -> bool
    {
        if (value.size() <= kPrefix.size() + kSuffix.size())
            return false;
        if (!value.starts_with(kPrefix) || !value.ends_with(kSuffix))
            return false;
        const std::string_view digits(value.data() + kPrefix.size(),
                                      value.size() - kPrefix.size() - kSuffix.size());
        for (char c : digits)
        {
            if (c < '0' || c > '9')
                return false;
        }
        return true;
    };

    std::atomic<int> writerIterations{ 0 };
    // A jthread, so an exception out of the reader's file handling stops and
    // joins the writer instead of terminating the test process.
    std::jthread writer([&](const std::stop_token& stop)
                        {
                            int i = 0;
                            while (!stop.stop_requested())
                            {
                                OloEngine::CrashReporter::SetTestContext(
                                    std::string(kPrefix) + std::to_string(i) + std::string(kSuffix));
                                if ((i & 7) == 0)
                                {
                                    OloEngine::CrashReporter::SetTestContext({});
                                }
                                ++i;
                                writerIterations.fetch_add(1, std::memory_order_release);
                                std::this_thread::yield();
                            } });

    // The reader runs until it has seen the writer advance, not for a fixed
    // number of reads alone: on a busy machine those can finish while the
    // writer is descheduled right after a clear. A context that differs from the
    // last one proves the writer published between two reads, and reads count
    // only from the first one, since earlier ones race against nothing. If the
    // deadline ends the loop first, the expectations after it fail.
    // A racy reporter tears only a few reads in many thousand, so the read count
    // is what makes this test catch one (1000 missed it in some runs).
    constexpr int kMinReads = 100'000;
    constexpr int kMinObservedPublishes = 40;
    constexpr int kPublishesPerReport = 10;
    constexpr int kMinReports = 4;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);

    int reads = 0;
    int observedPublishes = 0;
    int reportsChecked = 0;
    int reportsNamingTest = 0;
    std::string lastContext;
    while ((reads < kMinReads || observedPublishes < kMinObservedPublishes ||
            reportsNamingTest == 0) &&
           std::chrono::steady_clock::now() < deadline)
    {
        const std::string ctx = OloEngine::CrashReporter::GetTestContext();
        if (observedPublishes > 0)
            ++reads;
        if (ctx.empty() || ctx == lastContext)
            continue;
        EXPECT_TRUE(isValidPublishedContext(ctx))
            << "observed unexpected test context: " << ctx;
        lastContext = ctx;
        ++observedPublishes;
        if (observedPublishes % kPublishesPerReport != 0 ||
            (reportsChecked >= kMinReports && reportsNamingTest > 0))
            continue;

        // A report written during the concurrent updates must carry either no
        // Test: line (if cleared) or a complete, uncorrupted published
        // identifier. The directory is emptied after each one, so SlurpReport
        // finds the report just written.
        const std::string sentinel = "ConcurrentContext-Sentinel-" + std::to_string(reportsChecked) + "-End";
        OloEngine::CrashReporter::ReportFatalError(sentinel);
        const std::string report = SlurpReport(m_TempDir);
        EXPECT_NE(report.find("Detail: " + sentinel), std::string::npos)
            << "report " << reportsChecked << " is missing or stale";
        ++reportsChecked;

        constexpr std::string_view kTestPrefix = "\nTest:       ";
        if (const auto pos = report.find(kTestPrefix); pos != std::string::npos)
        {
            const auto valueStart = pos + kTestPrefix.size();
            const auto valueEnd = report.find('\n', valueStart);
            EXPECT_NE(valueEnd, std::string::npos);
            const std::string published = report.substr(valueStart, valueEnd - valueStart);
            EXPECT_TRUE(isValidPublishedContext(published))
                << "report carried corrupted test context: " << published;
            ++reportsNamingTest;
        }

        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(m_TempDir, ec))
        {
            std::filesystem::remove(entry.path(), ec);
        }
    }

    writer.request_stop();
    writer.join();

    EXPECT_GE(reads, kMinReads);
    EXPECT_GE(observedPublishes, kMinObservedPublishes)
        << "the writer published " << writerIterations.load(std::memory_order_relaxed) << " times";
    EXPECT_GE(reportsChecked, kMinReports);
    EXPECT_GE(reportsNamingTest, 1);

    // Clearing the test context must omit the Test: line from subsequent reports.
    OloEngine::CrashReporter::SetTestContext({});
    EXPECT_TRUE(OloEngine::CrashReporter::GetTestContext().empty());
    OloEngine::CrashReporter::ReportFatalError("ClearedContext-Sentinel");

    const std::string content = SlurpReport(m_TempDir);
    EXPECT_NE(content.find("ClearedContext-Sentinel"), std::string::npos);
    EXPECT_EQ(content.find("\nTest:"), std::string::npos)
        << "cleared test context should not emit a Test: line";
}

TEST(CrashReporterHandBack, TheRunsGpuLineSurvivesACaseThatWritesItsOwn)
{
    // ReportFatalErrorWritesReadableFile sets a fictitious GPU on the
    // process-wide reporter, and Init / Shutdown keep it: a run armed with
    // --olo-crash-dump-dir would then report "Test GPU (no driver)" for a
    // real crash in a later suite. The fixture's hand-back restores the run's.
    const std::string original = OloEngine::CrashReporter::GetGPUInfo();
    OloEngine::CrashReporter::SetGPUInfo("Run GPU sentinel");

    OloEngine::Tests::CrashDumps::SuspendForTest();
    OloEngine::CrashReporter::SetGPUInfo("Test GPU (no driver)");
    OloEngine::Tests::CrashDumps::ResumeAfterTest();

    const std::string after = OloEngine::CrashReporter::GetGPUInfo();
    OloEngine::CrashReporter::SetGPUInfo(original);
    EXPECT_EQ(after, "Run GPU sentinel");
}
