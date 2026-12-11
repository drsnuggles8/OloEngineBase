// OLO_TEST_LAYER: unit
//
// FPlatformProcess::RunHiddenCaptureStdout, which replaced _popen for the benchmark
// capture's git query (issue #2007). In the Windows-subsystem editor _popen opens a
// console window mid-capture and can return a stream that never ends; the
// replacement starts the child with CREATE_NO_WINDOW, reads its stdout through a
// pipe and gives up at a timeout.
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/HAL/PlatformProcess.h"

#include <chrono>
#include <string>

using namespace OloEngine;

TEST(PlatformProcessCapture, CapturesStdout)
{
    const auto output = FPlatformProcess::RunHiddenCaptureStdout("git --version", 10000);
    ASSERT_TRUE(output.has_value()) << "git is on PATH wherever the tests run (CI checks out with it)";
    EXPECT_NE(output->find("git version"), std::string::npos) << *output;
}

TEST(PlatformProcessCapture, NonZeroExitIsNullopt)
{
    EXPECT_FALSE(FPlatformProcess::RunHiddenCaptureStdout("git rev-parse --verify refs/heads/olo-no-such-ref-2007", 10000)
                     .has_value());
}

TEST(PlatformProcessCapture, MissingProgramIsNullopt)
{
    EXPECT_FALSE(FPlatformProcess::RunHiddenCaptureStdout("olo-no-such-program-2007", 10000).has_value());
}

// A child that outlives the timeout is killed and reported as no answer, instead of
// blocking the caller the way an endless _popen stream would.
TEST(PlatformProcessCapture, TimeoutKillsTheChild)
{
#ifdef OLO_PLATFORM_WINDOWS
    constexpr const char* kSlow = "ping -n 30 127.0.0.1";
#else
    constexpr const char* kSlow = "sleep 30";
#endif
    const auto start = std::chrono::steady_clock::now();
    const auto output = FPlatformProcess::RunHiddenCaptureStdout(kSlow, 300);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_FALSE(output.has_value());
    EXPECT_LT(elapsed, std::chrono::seconds(10)) << "the timeout did not stop a 30 s child";
}

// A child that never stops writing is still cut off at the deadline.
TEST(PlatformProcessCapture, TimeoutStopsAnEndlessWriter)
{
    // A loop that writes without pause: output is always waiting in the pipe, which
    // is the case the read loop used to spin in without looking at the clock.
#ifdef OLO_PLATFORM_WINDOWS
    constexpr const char* kEndless = "powershell -NoProfile -NonInteractive -Command while($true){'x'}";
#else
    constexpr const char* kEndless = "sh -c 'while :; do echo x; done'";
#endif
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(FPlatformProcess::RunHiddenCaptureStdout(kEndless, 1500).has_value());
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(15));
}
