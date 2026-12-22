// OLO_TEST_LAYER: unit

// Which resort a quick-save belongs to and what the Load page says about it (#2163): IDs that
// never collide with a resort on disk, rows with the local date and time, each resort's saves
// together, and a notice that outlives the session that asked for the save.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "Kestrel/Playtest/ResortSaves.h"

#include <gtest/gtest.h>

#include <chrono>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using ResortSaves::Kind;
    using SaveNotice = ResortSaves::Notice;

    namespace
    {
        [[nodiscard]] SaveFileInfo Save(const std::string& slot, const i64 savedAt, const std::string& name = {})
        {
            SaveFileInfo save;
            save.FilePath = "Saves/" + slot + ".olosave";
            save.Metadata.TimestampUTC = savedAt;
            save.Metadata.DisplayName = name;
            return save;
        }
    } // namespace

    TEST(KestrelResortSaves, ANewResortIsNumberedAfterEveryResortOnDisk)
    {
        EXPECT_EQ(ResortSaves::NewId(Kind::Sandbox, {}), "sandbox-1");
        const std::vector<std::string> slots{ "quicksave_0", "quicksave_2", "quicksave_sandbox-3_1", "quicksave_lab-7_0",
                                              "quicksave_sandbox-x_0", "quicksave_sandbox-_0", "manual_9_1" };
        EXPECT_EQ(ResortSaves::NewId(Kind::Sandbox, slots), "sandbox-8") << "one count for both kinds, so a number names one resort";
        EXPECT_EQ(ResortSaves::NewId(Kind::Lab, slots), "lab-8");
    }

    TEST(KestrelResortSaves, ContinueKeepsTheResortOfTheSave)
    {
        ResortSaves::CurrentResort resort;
        resort.Continue("quicksave_lab-4_2");
        EXPECT_EQ(resort.Id(), "lab-4");
        // Two new games in a row never share an ID, saved or not.
        resort.StartNew(Kind::Sandbox);
        const std::string first = resort.Id();
        resort.StartNew(Kind::Sandbox);
        EXPECT_NE(resort.Id(), first);
        // A save from before the IDs: the game gets its own, so the old file is never replaced.
        resort.Continue("quicksave_0");
        EXPECT_TRUE(resort.Id().starts_with("sandbox-")) << resort.Id();
    }

    TEST(KestrelResortSaves, ARowSaysTheKindTheLocalTimeAndWhatIsInTheResort)
    {
        // Noon UTC, so the test reads the same clock the page does.
        const std::time_t at = 1'797'940'800;
        std::tm local{};
        ASSERT_EQ(localtime_s(&local, &at), 0);
        const std::string time = std::format("{:02}:{:02}", local.tm_hour, local.tm_min);
        const std::string text = ResortSaves::LocalTime(at);
        EXPECT_NE(text.find("Dec 2026"), std::string::npos) << text;
        EXPECT_TRUE(text.ends_with(time)) << text;

        const auto row = ResortSaves::Describe(Save("quicksave_sandbox-4_1", at, "Sandbox 4: 3 January 1950, 09:20, 2 lifts"));
        EXPECT_EQ(row.Label, "Quick save, " + text);
        EXPECT_EQ(row.Detail, "3 January 1950, 09:20, 2 lifts");
        EXPECT_EQ(ResortSaves::ResortName("quicksave_sandbox-4_1"), "Sandbox 4");
        EXPECT_EQ(ResortSaves::ResortName("quicksave_lab-5_0"), "First Descent lab 5");

        const auto old = ResortSaves::Describe(Save("quicksave_1", at, "Quick Save"));
        EXPECT_EQ(old.Label, "Quick save, " + text);
        EXPECT_EQ(old.Detail, "");
        EXPECT_EQ(ResortSaves::ResortName("quicksave_1"), "Earlier saves");
        EXPECT_EQ(ResortSaves::LocalTime(0), "unknown time");
    }

    TEST(KestrelResortSaves, ThePageKeepsEachResortTogetherTheLastPlayedFirst)
    {
        std::vector<SaveFileInfo> saves{ Save("quicksave_0", 900), Save("quicksave_sandbox-1_0", 500), Save("quicksave_lab-2_0", 950),
                                         Save("quicksave_sandbox-1_1", 1000), Save("quicksave_lab-2_1", 100) };
        ResortSaves::SortByResort(saves);
        std::vector<std::string> order;
        for (const auto& save : saves)
            order.push_back(save.FilePath.stem().string());
        const std::vector<std::string> expected{ "quicksave_sandbox-1_1", "quicksave_sandbox-1_0", "quicksave_lab-2_0", "quicksave_lab-2_1",
                                                 "quicksave_0" };
        EXPECT_EQ(order, expected);
    }

    TEST(KestrelResortSaves, TheNoticeSaysSavedOrWhyNotForAFewSeconds)
    {
        using namespace std::chrono_literals;
        SaveNotice notice;
        EXPECT_TRUE(notice.Text().empty());
        const auto saved = notice.Begin("Sandbox 4");
        EXPECT_TRUE(notice.Saving());
        EXPECT_EQ(notice.Text(), "Saving...");
        saved(SaveLoadResult::Success, "quicksave_sandbox-4_1");
        EXPECT_FALSE(notice.Saving());
        EXPECT_FALSE(notice.Failed());
        EXPECT_EQ(notice.Text(), "Saved Sandbox 4.");
        EXPECT_TRUE(notice.Text(SaveNotice::Clock::now() + 6s).empty());

        const auto failed = notice.Begin("Sandbox 4");
        failed(SaveLoadResult::IOError, "quicksave_sandbox-4_2");
        EXPECT_TRUE(notice.Failed());
        EXPECT_NE(notice.Text().find("could not be written"), std::string_view::npos) << notice.Text();
        EXPECT_FALSE(notice.Text(SaveNotice::Clock::now() + 6s).empty()) << "a failure stays longer than a success";
    }

    TEST(KestrelResortSaves, ASaveMayFinishAfterItsSession)
    {
        std::optional<SaveNotice> notice{ std::in_place };
        const auto done = notice->Begin("Sandbox 1");
        notice.reset();
        done(SaveLoadResult::Success, "quicksave_sandbox-1_0"); // Under ASan: no use after free.
    }
} // namespace Kestrel::Tests
#endif
