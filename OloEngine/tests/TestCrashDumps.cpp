#include "OloEnginePCH.h"
#include "TestCrashDumps.h"

#include "OloEngine/Debug/CrashReporter.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"
#include "CrashDialogGuard.h"
#include "TestOptions.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <string>

namespace OloEngine::Tests::CrashDumps
{
    namespace
    {
        std::filesystem::path s_Dir;
        bool s_Armed = false;
        // The run's GPU line and active test identifier while a case writes its
        // own ("Test GPU (no driver)"): Init and Shutdown keep them, so a later
        // crash would report the case's fiction unless they are handed back.
        std::string s_RunGPUInfo;
        std::string s_RunTestContext;

        void Arm()
        {
            CrashReporter::SetHeadless(true); // nobody is there to dismiss a dialog
            CrashReporter::SetApplicationInfo("OloEngine-Tests", "test run");
#ifdef _WIN32
            CrashReporterPlatform::SetMiniDumpWriter(CrashDialogGuard::WriteDump); // to the same directory
#endif
            CrashReporter::Init(s_Dir);
            s_Armed = true;
        }

        // The report's Test field carries the running test separately from
        // Application metadata, so a case that constructs an Application
        // (which calls SetApplicationInfo) cannot overwrite it.
        class RunningTestName final : public ::testing::EmptyTestEventListener
        {
          public:
            void OnTestStart(const ::testing::TestInfo& info) override
            {
                CrashReporter::SetTestContext(
                    std::string(info.test_suite_name()) + "." + info.name());
            }
        };
    } // namespace

    void ArmFromOptions()
    {
        const std::string& dir = Options().CrashDumpDir;
        if (dir.empty())
            return;
        std::error_code ec;
        s_Dir = std::filesystem::absolute(dir, ec);
        if (ec)
            s_Dir = dir;
        Arm();
        ::testing::UnitTest::GetInstance()->listeners().Append(new RunningTestName());
        std::printf("[ CRASH DUMPS ] armed: a crash outside gtest's catch writes to %s\n", s_Dir.string().c_str());
    }

    void SuspendForTest()
    {
        s_RunGPUInfo = CrashReporter::GetGPUInfo();
        s_RunTestContext = CrashReporter::GetTestContext();
        CrashReporter::SetTestContext({});
        if (s_Armed)
        {
            CrashReporter::Shutdown();
            CrashReporterPlatform::SetMiniDumpWriter(nullptr);
        }
    }

    void ResumeAfterTest()
    {
        CrashReporter::SetGPUInfo(s_RunGPUInfo);
        CrashReporter::SetTestContext(s_RunTestContext);
        if (!s_Armed)
            return;
        Arm();
        // The case named its own application too: a crash before the next
        // case starts names the case that was running.
        if (const auto* info = ::testing::UnitTest::GetInstance()->current_test_info())
            RunningTestName().OnTestStart(*info);
    }
} // namespace OloEngine::Tests::CrashDumps
