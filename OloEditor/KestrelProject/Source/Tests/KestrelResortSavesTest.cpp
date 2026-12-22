// OLO_TEST_LAYER: unit

// Which resort a quick-save belongs to and what the Load page says about it (#2163): IDs that
// never collide with a resort on disk, rows with the local date and time, each resort's saves
// together, and a notice that outlives the session that asked for the save.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/ResortSaves.h"

#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/NamedThreads.h"
#include "Platform/Windows/WindowsHWrapper.h"

#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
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
        EXPECT_EQ(ResortSaves::NextNumber({}), 1u);
        const std::vector<std::string> slots{ "quicksave_0", "quicksave_2", "quicksave_sandbox-3_1", "quicksave_lab-7_0",
                                              "save_sandbox-5_12", "quicksave_sandbox-x_0", "quicksave_sandbox-_0", "manual_9_1" };
        EXPECT_EQ(ResortSaves::NextNumber(slots), 8u) << "one count for both kinds and every kind of save";
    }

    // The IDs are reserved in the save folder, so these have one of their own.
    class KestrelResortIds : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ProjectConfig config;
            config.Name = "kestrel-resort-ids";
            config.AssetDirectory = "Assets";
            Project::NewInMemory(FreshTempDir("resort-ids"), config);
            std::filesystem::create_directories(SaveGameManager::GetSaveDirectory());
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
        }
        void TearDown() override
        {
            Project::RestoreActive(m_PreviousProject, m_PreviousAssets);
        }
        // What the game leaves in the folder between saves.
        [[nodiscard]] static sizet Markers()
        {
            std::error_code ec;
            return static_cast<sizet>(std::distance(std::filesystem::directory_iterator(SaveGameManager::GetSaveDirectory() / "Reserved", ec), {}));
        }
        Ref<Scene> m_Scene;

      private:
        Ref<Project> m_PreviousProject = Project::GetActive();
        Ref<AssetManagerBase> m_PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
    };

    TEST_F(KestrelResortIds, TwoGamesStartedBeforeEitherSavesGetTwoResorts)
    {
        // As two copies of KESTREL running from one folder: nothing is on disk yet but the reservation.
        ResortSaves::CurrentResort first;
        ResortSaves::CurrentResort second;
        first.StartNew(Kind::Sandbox);
        second.StartNew(Kind::Lab);
        EXPECT_EQ(first.QuickSave(*m_Scene).value().Group, "sandbox-1");
        EXPECT_EQ(second.QuickSave(*m_Scene).value().Group, "lab-2");
        EXPECT_EQ(first.QuickSave(*m_Scene).value().Group, "sandbox-1") << "the ID of a saved game never changes";

        // Two games continued from the same save share the resort, but not a named slot while one is written.
        second.Continue("quicksave_sandbox-1_0");
        EXPECT_NE(first.NewNamedSlot(), second.NewNamedSlot());
    }

    TEST_F(KestrelResortIds, NeitherACancelledNorAFailedSaveTakesANumber)
    {
        ResortSaves::CurrentResort resort;
        resort.StartNew(Kind::Sandbox);
        EXPECT_EQ(resort.DefaultName(*m_Scene), "Sandbox 1"); // The Save page was opened, and left.
        EXPECT_EQ(Markers(), 0u);
        resort.StartNew(Kind::Sandbox);
        EXPECT_EQ(resort.NewNamedSlot(), "save_sandbox-1_1");
        EXPECT_EQ(Markers(), 2u) << "the resort and the slot, while the save is written";
        bool told = false;
        resort.WhenEnded([&](SaveLoadResult, const std::string&)
                         { told = true; })(SaveLoadResult::IOError, "save_sandbox-1_1");
        EXPECT_TRUE(told);
        EXPECT_EQ(Markers(), 0u) << "the failed save gave both back";
        EXPECT_EQ(resort.NewNamedSlot(), "save_sandbox-1_1") << "the next try is the same resort";
        resort.WhenEnded({})(SaveLoadResult::Success, "save_sandbox-1_1");
        EXPECT_EQ(Markers(), 1u) << "a saved resort keeps its number";
        ResortSaves::CurrentResort next;
        next.StartNew(Kind::Sandbox);
        EXPECT_EQ(next.QuickSave(*m_Scene).value().Group, "sandbox-2");
    }

    TEST_F(KestrelResortIds, WithoutAReservationNothingIsSavedAndTheNoticeSaysSo)
    {
        // A file where the markers' folder belongs: the save folder can be written, but nothing
        // can be reserved, so a second game would get the same resort.
        const auto blocked = SaveGameManager::GetSaveDirectory() / "Reserved";
        std::ofstream(blocked) << "x";
        ResortSaves::CurrentResort resort;
        ResortSaves::Notice notice;
        resort.StartNew(Kind::Sandbox);
        EXPECT_FALSE(resort.QuickSave(*m_Scene));
        EXPECT_EQ(resort.NewNamedSlot(), "");
        ResortSaves::QuickSave(*m_Scene, resort, notice);
        Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
        EXPECT_FALSE(notice.Saving());
        EXPECT_TRUE(notice.Failed());
        EXPECT_NE(notice.Text().find("could not be written"), std::string_view::npos) << notice.Text();
        EXPECT_TRUE(SaveGameManager::EnumerateSaves().empty());

        // A resort continued from a save has its number, but not the slot of a new named save.
        ResortSaves::CurrentResort continued;
        continued.Continue("quicksave_sandbox-7_0");
        EXPECT_EQ(continued.QuickSave(*m_Scene).value().Group, "sandbox-7");
        EXPECT_EQ(continued.NewNamedSlot(), "");

        // It works again as soon as the folder does.
        std::filesystem::remove(blocked);
        EXPECT_EQ(resort.NewNamedSlot(), "save_sandbox-1_1");
    }

    TEST_F(KestrelResortIds, AMarkerTheOtherGameIsJustDeletingIsWaitedFor)
    {
        // Deleted, but still open somewhere: Windows refuses access to the name until it is closed.
        const auto marker = SaveGameManager::GetSaveDirectory() / "Reserved" / "save_sandbox-1_1";
        std::filesystem::create_directories(marker.parent_path());
        const HANDLE deleting = CreateFileW(marker.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(deleting, INVALID_HANDLE_VALUE);
        FILE_DISPOSITION_INFO disposition{ TRUE };
        ASSERT_TRUE(SetFileInformationByHandle(deleting, FileDispositionInfo, &disposition, sizeof(disposition)));
        ResortSaves::CurrentResort resort;
        resort.Continue("quicksave_sandbox-1_0");
        EXPECT_EQ(resort.NewNamedSlot(), "") << "a name that stays refused is not handed out";

        // Closed between the first try and the second.
        u32 pauses = 0;
        const auto pause = std::exchange(ResortSaves::ReservePause(), [&]()
                                         {
            if (++pauses == 1)
                CloseHandle(deleting); });
        const std::string slot = resort.NewNamedSlot();
        ResortSaves::ReservePause() = pause;
        EXPECT_EQ(slot, "save_sandbox-1_1") << "a save would have failed for no reason";
        EXPECT_EQ(pauses, 1u);
        if (pauses == 0)
            CloseHandle(deleting);
    }

    TEST_F(KestrelResortIds, TwoGamesNeverGetANamedSlotTheOtherJustFilled)
    {
        // Both continue one resort and save as fast as they can: a slot can be reserved, written
        // and released by one game while the other is between its look and its reservation.
        std::atomic<u32> occupied{ 0 };
        std::atomic<u32> refused{ 0 };
        std::barrier round(2); // Both look for the same free slot, every time.
        const auto play = [&]()
        {
            ResortSaves::CurrentResort resort;
            resort.Continue("quicksave_sandbox-1_0");
            for (int i = 0; i < 100; ++i)
            {
                round.arrive_and_wait();
                const std::string slot = resort.NewNamedSlot();
                const auto path = SaveGameManager::GetSaveFilePath(slot);
                if (slot.empty())
                    ++refused;
                else if (std::filesystem::exists(path))
                    ++occupied;
                else
                    std::ofstream(path) << "x";
                resort.WhenEnded({})(SaveLoadResult::Success, slot);
            }
        };
        std::thread other(play);
        play();
        other.join();
        EXPECT_EQ(occupied.load(), 0u) << "a named save was overwritten without a question";
        EXPECT_EQ(refused.load(), 0u);
        EXPECT_EQ(Markers(), 0u);
    }

    TEST(KestrelResortSaves, TheRowShowsTheFilesTimeWhenTheClockWasSetBack)
    {
        // The stamp keeps the save the newest of its resort; it was written an hour before that.
        auto save = Save("quicksave_sandbox-4_1", 1'797'940'800 + 3600);
        save.WrittenAt = std::chrono::clock_cast<std::chrono::file_clock>(std::chrono::sys_seconds(std::chrono::seconds(1'797'940'800)));
        EXPECT_EQ(ResortSaves::Describe(save).Label, "Quick save, " + ResortSaves::LocalTime(1'797'940'800));
        EXPECT_EQ(ResortSaves::SavedAt(save), 1'797'940'800 + 3600);
        // A file copied later than the save was made: the save's own time.
        save.Metadata.TimestampUTC = 1'797'940'800 - 86'400;
        EXPECT_EQ(ResortSaves::Describe(save).Label, "Quick save, " + ResortSaves::LocalTime(1'797'940'800 - 86'400));
    }

    TEST_F(KestrelResortIds, ContinueKeepsTheResortOfTheSave)
    {
        ResortSaves::CurrentResort resort;
        resort.Continue("quicksave_lab-4_2");
        EXPECT_EQ(resort.Id(), "lab-4");
        resort.Continue("save_sandbox-9_1");
        EXPECT_EQ(resort.Id(), "sandbox-9");
        // A save from before the IDs: the game gets its own, so the old file is never replaced.
        resort.Continue("quicksave_0");
        EXPECT_TRUE(resort.Id().starts_with("sandbox-")) << resort.Id();
        EXPECT_NE(resort.Id(), "sandbox-9");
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

        // Two saves of the same second: the file written last is the newer one.
        std::vector<SaveFileInfo> tied{ Save("quicksave_sandbox-1_0", 500), Save("quicksave_sandbox-1_1", 500) };
        const auto now = std::filesystem::file_time_type::clock::now();
        tied[0].WrittenAt = now - std::chrono::milliseconds(200);
        tied[1].WrittenAt = now;
        ResortSaves::SortByResort(tied);
        EXPECT_EQ(tied[0].FilePath.stem().string(), "quicksave_sandbox-1_1");
    }

    TEST(KestrelResortSaves, TheNoticeSaysSavedOrWhyNotForAFewSeconds)
    {
        using namespace std::chrono_literals;
        SaveNotice notice;
        EXPECT_TRUE(notice.Text().empty());
        const auto saved = notice.Begin("Sandbox 4");
        EXPECT_TRUE(notice.Saving());
        EXPECT_EQ(notice.Text(), "Saving...");
        EXPECT_EQ(notice.Text(SaveNotice::Clock::now() + 1h), "Saving...") << "a slow disk is still saving";
        EXPECT_EQ(notice.Finished(), 0u);
        saved(SaveLoadResult::Success, "quicksave_sandbox-4_1");
        EXPECT_FALSE(notice.Saving());
        EXPECT_EQ(notice.Finished(), 1u);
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
