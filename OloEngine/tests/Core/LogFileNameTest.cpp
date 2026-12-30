// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"

#include "OloEngine/Core/Log.h"
#include "TestTempDir.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// The log's file name is read back after it was opened: olo_asset_pack_build
// re-reads the warnings its build logged from Log::GetLogFileName(). The name
// used to be relative, so once anything changed the working directory (the
// renderer tests move it to OloEditor/) a reader opened a different file and
// found none of the lines the sink had written. In the full suite that made
// McpAssetPackBuild.RealBuildAutoSavesPollsAndReturnsWarningsWithBothCompressionSettings
// report no warnings, and pass when run alone. An absolute name cannot be
// redirected by a later cwd change; this test does not change the cwd itself,
// because the process is shared with whatever earlier tests left running.

namespace OloEngine::Tests
{
    namespace fs = std::filesystem;

    TEST(LogFileName, IsAbsoluteAndNamesTheFileTheSinkWrites)
    {
        Log::Initialize();
        const fs::path logFile = Log::Get().GetLogFileName();
        ASSERT_TRUE(logFile.is_absolute()) << logFile.string();

        const std::string marker = "LogFileNameTest marker 7f3a91";
        OLO_CORE_WARN("{}", marker);

        std::ifstream in(logFile, std::ios::binary);
        ASSERT_TRUE(in) << "cannot reopen " << logFile.string();
        std::stringstream text;
        text << in.rdbuf();
        EXPECT_NE(text.str().find(marker), std::string::npos)
            << "the line just logged is not in the file GetLogFileName() names";
    }

    // A run that crashed lost its log as soon as the program was started again.
    TEST(LogFileName, KeepsTheLogsOfTheLastRuns)
    {
        const fs::path folder = TempDir("kept-logs");
        const fs::path log = folder / "OloEngine.log";
        const auto run = [&log](const std::string& text, std::chrono::hours ago)
        {
            std::ofstream(log, std::ios::binary) << text;
            fs::last_write_time(log, fs::file_time_type::clock::now() - ago);
        };
        const auto kept = [&folder]()
        {
            std::vector<fs::path> files;
            for (const auto& entry : fs::directory_iterator(folder / "Logs"))
                files.push_back(entry.path());
            std::ranges::sort(files);
            std::vector<std::string> texts;
            for (const auto& file : files)
            {
                std::ifstream in(file, std::ios::binary);
                std::stringstream text;
                text << in.rdbuf();
                texts.push_back(text.str());
            }
            return texts;
        };

        EXPECT_FALSE(Log::ArchiveLogFile(log, 3)) << "there is none yet";
        run("off", std::chrono::hours(9));
        EXPECT_FALSE(Log::ArchiveLogFile(log, 0)) << "not asked for";
        EXPECT_TRUE(fs::exists(log));

        for (int i = 5; i > 0; --i)
        {
            run("run " + std::to_string(i), std::chrono::hours(i));
            EXPECT_TRUE(Log::ArchiveLogFile(log, 3));
            EXPECT_FALSE(fs::exists(log));
        }
        EXPECT_EQ(kept(), (std::vector<std::string>{ "run 3", "run 2", "run 1" }));

        // Starts that crash at once end in the same second: the newest are kept of those too, also when
        // older ones of that second were deleted before.
        // In the middle of one, so none of them slips into the next.
        const auto now = std::chrono::system_clock::now();
        const auto crash = fs::file_time_type::clock::now() - std::chrono::minutes(30) -
                           std::chrono::duration_cast<std::chrono::microseconds>(now - std::chrono::floor<std::chrono::seconds>(now)) + std::chrono::milliseconds(500);
        for (int i = 1; i <= 12; ++i)
        {
            std::ofstream(log, std::ios::binary) << "crash " << i;
            fs::last_write_time(log, crash);
            EXPECT_TRUE(Log::ArchiveLogFile(log, i < 7 ? 20 : 3));
        }
        EXPECT_EQ(kept(), (std::vector<std::string>{ "crash 10", "crash 11", "crash 12" }));
        // The clock went back an hour: the older log has the later name.
        const auto earlier = folder / "Logs" / "OloEngine-2199-01-01_00-00-00.log";
        std::ofstream(earlier, std::ios::binary) << "before the clock went back";
        fs::last_write_time(earlier, fs::file_time_type::clock::now() - std::chrono::hours(1));
        run("after", std::chrono::hours(0));
        EXPECT_TRUE(Log::ArchiveLogFile(log, 3));
        EXPECT_EQ(kept(), (std::vector<std::string>{ "crash 11", "crash 12", "after" }));

        // A file of someone else's in there is not a log of ours, not even a renamed copy of one.
        std::ofstream(folder / "Logs" / "OloEngine-2020-01-01_00-00-00-crash.log") << "copy";
        std::ofstream(folder / "Logs" / "OloEngine-notes.log") << "mine";
        // A clock that was set back does not cost the newest log either.
        const auto ahead = folder / "Logs" / "OloEngine-2020-01-02_00-00-00.log";
        std::ofstream(ahead, std::ios::binary) << "before the clock was set back";
        fs::last_write_time(ahead, fs::file_time_type::clock::now() + std::chrono::hours(5));
        // Nor does a file nobody can name in this code page.
        std::ofstream(folder / "Logs" / u8"\u96ea.txt") << "snow";
        run("run 0", std::chrono::hours(0));
        EXPECT_TRUE(Log::ArchiveLogFile(log, 1));
        EXPECT_EQ(kept(), (std::vector<std::string>{ "copy", "run 0", "mine", "snow" }));
    }
} // namespace OloEngine::Tests
