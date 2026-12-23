// OLO_TEST_LAYER: unit

#include "TestProcessLaunch.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

#ifndef OLO_TEST_SELF_EXE
#error "OLO_TEST_SELF_EXE must be defined by OloEngine/tests/CMakeLists.txt"
#endif

namespace
{
    // Set only for the child the last test launches: the probe ends its process.
    constexpr const char* kProbeVariable = "OLO_TEST_PROGRESS_OUTPUT_PROBE";

    void SetProbe(const char* value)
    {
#if defined(_WIN32)
        ::_putenv_s(kProbeVariable, value != nullptr ? value : "");
#else
        if (value != nullptr)
            ::setenv(kProbeVariable, value, 1);
        else
            ::unsetenv(kProbeVariable);
#endif
    }
} // namespace

TEST(TestProcessOutput, FullCapturePreservesStartupAfterVerboseLogging)
{
    const auto path = OloEngine::Tests::TempFile("verbose-startup.out");
    const std::string startup = "Mono debugging disabled\n";
    const std::string shutdown = "clean shutdown\n";
    const std::string text = startup + std::string(128 * 1024, 'x') + shutdown;
    {
        std::ofstream output(path, std::ios::binary);
        output << text;
    }

    EXPECT_EQ(OloEngine::Tests::ReadCapturedOutput(path, 0), text);
    const auto tail = OloEngine::Tests::ReadCapturedOutput(path);
    EXPECT_EQ(tail.find(startup), std::string::npos);
    EXPECT_TRUE(tail.ends_with(shutdown));
}

// Ends the process without flushing, so its output holds only what had already
// left it: what a reader of the log of a still-running process sees.
TEST(TestProcessOutputProbe, PrintsProgressThenExitsWithoutFlushing)
{
    if (std::getenv(kProbeVariable) == nullptr)
    {
        GTEST_SKIP() << "runs only in the child TestProcessOutput.* launches (it ends the process)";
    }
    std::cout << "cout-progress-row\n";
    std::printf("printf-progress-row\n");
#if defined(_WIN32)
    // Not _Exit: the CRT DLL flushes stdout as it unloads.
    ::TerminateProcess(::GetCurrentProcess(), 0);
#else
    std::_Exit(0);
#endif
}

TEST(TestProcessOutput, ProgressReachesARedirectedLogAtOnce)
{
    SetProbe("1");
    const auto child = OloEngine::Tests::RunProcessWithTimeout(
        OLO_TEST_SELF_EXE,
        { "--gtest_filter=TestProcessOutputProbe.PrintsProgressThenExitsWithoutFlushing" }, "", 120000, 0);
    SetProbe(nullptr);
    ASSERT_TRUE(child.Launched) << child.Error;
    ASSERT_FALSE(child.TimedOut) << child.Output;
    ASSERT_EQ(child.ExitCode, 0) << child.Output;
    EXPECT_NE(child.Output.find("cout-progress-row"), std::string::npos)
        << "a running tool's rows stay in the buffer, so its log stops while it works:\n"
        << child.Output;
    EXPECT_NE(child.Output.find("printf-progress-row"), std::string::npos) << child.Output;
}
