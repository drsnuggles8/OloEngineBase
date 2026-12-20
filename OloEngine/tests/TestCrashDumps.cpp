#include "OloEnginePCH.h"
#include "TestCrashDumps.h"

#include "OloEngine/Debug/CrashReporter.h"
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

        void Arm()
        {
            CrashReporter::SetHeadless(true); // nobody is there to dismiss a dialog
            CrashReporter::Init(s_Dir);
            s_Armed = true;
        }

        // The report's application name is the running test: the crash this
        // exists for kills the process before gtest prints anything for it.
        class RunningTestName final : public ::testing::EmptyTestEventListener
        {
          public:
            void OnTestStart(const ::testing::TestInfo& info) override
            {
                CrashReporter::SetApplicationInfo(
                    std::string("OloEngine-Tests ") + info.test_suite_name() + "." + info.name(), "test run");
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
        if (s_Armed)
            CrashReporter::Shutdown();
    }

    void ResumeAfterTest()
    {
        if (s_Armed)
            Arm();
    }
} // namespace OloEngine::Tests::CrashDumps
