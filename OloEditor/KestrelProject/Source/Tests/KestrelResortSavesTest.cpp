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
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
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
        // The names before #2208 count too: a new game never gets the number of an old resort.
        const std::vector<std::string> slots{ "quicksave_0", "quicksave_2", "quicksave_resort-3_1", "quicksave_lab-7_0", "quicksave_sandbox-6_0",
                                              "save_resort-5_12", "quicksave_resort-x_0", "quicksave_resort-_0", "manual_9_1" };
        EXPECT_EQ(ResortSaves::NextNumber(slots), 8u) << "one count for every kind of resort and of save";
        const std::vector<std::string> autosaved{ "quicksave_resort-2_0", "autosave_resort-9_1" };
        EXPECT_EQ(ResortSaves::NextNumber(autosaved), 10u) << "a resort with autosaves only has its number too";
    }

    // #2164: due after the chosen minutes of play, counted again from each save; never when off.
    TEST(KestrelResortSaves, AnAutosaveIsDueAfterTheChosenMinutesOfPlay)
    {
        ResortSaves::AutoSaveTimer timer;
        EXPECT_FALSE(timer.Played(599.0));
        EXPECT_TRUE(timer.Played(1.0)) << "ten minutes by default";
        EXPECT_TRUE(timer.Played(0.0)) << "it stays due until a save is queued";
        timer.Restart();
        EXPECT_FALSE(timer.Played(599.0));
        timer.SetMinutes(5);
        EXPECT_TRUE(timer.Played(0.0)) << "a shorter interval is due at once when its time is past";
        timer.SetMinutes(0);
        EXPECT_FALSE(timer.Enabled());
        EXPECT_FALSE(timer.Played(1.0e6));

        // A world that did not change since its last save is not saved, and waits a whole interval again.
        ResortSaves::AutoSaveTimer changes;
        EXPECT_FALSE(changes.Due(600.0, false));
        EXPECT_FALSE(changes.Due(599.0, true));
        EXPECT_TRUE(changes.Due(1.0, true));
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
        first.StartNew();
        second.StartNew();
        EXPECT_EQ(first.RotatingSave(*m_Scene).value().Group, "resort-1");
        EXPECT_EQ(second.RotatingSave(*m_Scene).value().Group, "resort-2");
        EXPECT_EQ(first.RotatingSave(*m_Scene).value().Group, "resort-1") << "the ID of a saved game never changes";

        // Two games continued from the same save share the resort, but not a named slot while one is written.
        second.Continue("quicksave_resort-1_0");
        EXPECT_NE(first.NewNamedSlot(), second.NewNamedSlot());
    }

    // #2164: what was saved belongs to one game. A new or continued game starts with nothing
    // saved, and a save of the game before that ends later is not this one's.
    TEST_F(KestrelResortIds, WhatAnEarlierGameSavedIsNotTheNextOnes)
    {
        ResortSaves::CurrentResort resort;
        resort.StartNew();
        EXPECT_TRUE(resort.ChangedSinceSave(*m_Scene)) << "nothing is saved before the first save";
        resort.WhenEnded(*m_Scene, {})(SaveLoadResult::Success, "autosave_resort-1_0");
        EXPECT_FALSE(resort.ChangedSinceSave(*m_Scene));
        auto lateEnd = resort.WhenEnded(*m_Scene, {});
        resort.StartNew();
        EXPECT_TRUE(resort.ChangedSinceSave(*m_Scene)) << "the new game took the old one's save for its own";
        lateEnd(SaveLoadResult::Success, "autosave_resort-1_1");
        EXPECT_TRUE(resort.ChangedSinceSave(*m_Scene)) << "the old game's save, ending late, counted for the new one";
        resort.Loaded(*m_Scene);
        EXPECT_FALSE(resort.ChangedSinceSave(*m_Scene)) << "a loaded game holds nothing unsaved";
        resort.Continue("autosave_resort-1_0");
        EXPECT_TRUE(resort.ChangedSinceSave(*m_Scene));
    }

    TEST_F(KestrelResortIds, NeitherACancelledNorAFailedSaveTakesANumber)
    {
        ResortSaves::CurrentResort resort;
        resort.StartNew();
        EXPECT_EQ(resort.OfferedSaveName(*m_Scene), "Resort 1"); // The Save page was opened, and left.
        EXPECT_EQ(Markers(), 0u);
        resort.StartNew();
        EXPECT_EQ(resort.NewNamedSlot(), "save_resort-1_1");
        EXPECT_EQ(Markers(), 2u) << "the resort and the slot, while the save is written";
        bool told = false;
        resort.WhenEnded(*m_Scene, [&](SaveLoadResult, const std::string&)
                         { told = true; })(SaveLoadResult::IOError, "save_resort-1_1");
        EXPECT_TRUE(told);
        EXPECT_EQ(Markers(), 0u) << "the failed save gave both back";
        EXPECT_EQ(resort.NewNamedSlot(), "save_resort-1_1") << "the next try is the same resort";
        resort.WhenEnded(*m_Scene, {})(SaveLoadResult::Success, "save_resort-1_1");
        EXPECT_EQ(Markers(), 1u) << "a saved resort keeps its number";
        ResortSaves::CurrentResort next;
        next.StartNew();
        EXPECT_EQ(next.RotatingSave(*m_Scene).value().Group, "resort-2");
    }

    TEST_F(KestrelResortIds, WithoutAReservationNothingIsSavedAndTheNoticeSaysSo)
    {
        // A file where the markers' folder belongs: the save folder can be written, but nothing
        // can be reserved, so a second game would get the same resort.
        const auto blocked = SaveGameManager::GetSaveDirectory() / "Reserved";
        std::ofstream(blocked) << "x";
        ResortSaves::CurrentResort resort;
        ResortSaves::Notice notice;
        resort.StartNew();
        EXPECT_FALSE(resort.RotatingSave(*m_Scene));
        EXPECT_EQ(resort.NewNamedSlot(), "");
        ResortSaves::QuickSave(*m_Scene, resort, notice);
        Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
        EXPECT_FALSE(notice.Saving());
        EXPECT_TRUE(notice.Failed());
        EXPECT_NE(notice.Text().find("could not be written"), std::string_view::npos) << notice.Text();
        EXPECT_TRUE(SaveGameManager::EnumerateSaves().empty());

        // A resort continued from a save has its number, but not the slot of a new named save.
        ResortSaves::CurrentResort continued;
        continued.Continue("quicksave_resort-7_0");
        EXPECT_EQ(continued.RotatingSave(*m_Scene).value().Group, "resort-7");
        EXPECT_EQ(continued.NewNamedSlot(), "");

        // It works again as soon as the folder does.
        std::filesystem::remove(blocked);
        EXPECT_EQ(resort.NewNamedSlot(), "save_resort-1_1");
    }

    TEST_F(KestrelResortIds, AMarkerTheOtherGameIsJustDeletingIsWaitedFor)
    {
        // Deleted, but still open somewhere: Windows refuses access to the name until it is closed.
        const auto marker = SaveGameManager::GetSaveDirectory() / "Reserved" / "save_resort-1_1";
        std::filesystem::create_directories(marker.parent_path());
        const HANDLE deleting = CreateFileW(marker.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(deleting, INVALID_HANDLE_VALUE);
        FILE_DISPOSITION_INFO disposition{ TRUE };
        ASSERT_TRUE(SetFileInformationByHandle(deleting, FileDispositionInfo, &disposition, sizeof(disposition)));
        ResortSaves::CurrentResort resort;
        resort.Continue("quicksave_resort-1_0");
        EXPECT_EQ(resort.NewNamedSlot(), "") << "a name that stays refused is not handed out";

        // Closed between the first try and the second.
        u32 pauses = 0;
        const auto pause = std::exchange(ResortSaves::ReservePause(), [&]()
                                         {
            if (++pauses == 1)
                CloseHandle(deleting); });
        const std::string slot = resort.NewNamedSlot();
        ResortSaves::ReservePause() = pause;
        EXPECT_EQ(slot, "save_resort-1_1") << "a save would have failed for no reason";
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
            resort.Continue("quicksave_resort-1_0");
            // A world of its own: two games never share one.
            Ref<Scene> world = Scene::Create();
            world->SetRenderingEnabled(false);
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
                resort.WhenEnded(*world, {})(SaveLoadResult::Success, slot);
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
        auto save = Save("quicksave_resort-4_1", 1'797'940'800 + 3600);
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
        EXPECT_EQ(resort.Id(), "lab-4") << "a resort from before #2208 keeps its files";
        EXPECT_EQ(resort.Name(), "Resort 4");
        resort.Continue("save_resort-9_1");
        EXPECT_EQ(resort.Id(), "resort-9");
        // A save from before the IDs: the game gets its own, so the old file is never replaced.
        resort.Continue("quicksave_0");
        EXPECT_TRUE(resort.Id().starts_with("resort-")) << resort.Id();
        EXPECT_NE(resort.Id(), "resort-9");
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

        const auto row = ResortSaves::Describe(Save("quicksave_resort-4_1", at, "Falkenalm: 3 January 1950, 09:20, 2 lifts"));
        EXPECT_EQ(row.Label, "Quick save, " + text);
        EXPECT_EQ(row.Detail, "3 January 1950, 09:20, 2 lifts");
        const auto named = ResortSaves::Describe(Save("save_resort-4_1", at, "Falkenalm: 3 January 1950, 09:20, 2 lifts: Note: try again"));
        EXPECT_EQ(named.Label, "Note: try again") << "the player's own words are kept whole";
        EXPECT_EQ(named.Detail, "Named save, " + text + ". 3 January 1950, 09:20, 2 lifts");
        EXPECT_EQ(ResortSaves::DefaultName("quicksave_resort-4_1"), "Resort 4");

        const auto old = ResortSaves::Describe(Save("quicksave_1", at, "Quick Save"));
        EXPECT_EQ(old.Label, "Quick save, " + text);
        EXPECT_EQ(old.Detail, "");
        EXPECT_EQ(ResortSaves::DefaultName("quicksave_1"), "Earlier saves");
        EXPECT_EQ(ResortSaves::LocalTime(0), "unknown time");
    }

    TEST(KestrelResortSaves, ThePageKeepsEachResortTogetherTheLastPlayedFirst)
    {
        std::vector<std::string> order;
        for (const auto& resort : ResortSaves::ByResort({ Save("quicksave_0", 900), Save("quicksave_resort-1_0", 500), Save("quicksave_lab-2_0", 950),
                                                          Save("quicksave_resort-1_1", 1000), Save("quicksave_lab-2_1", 100) }))
        {
            for (const auto& save : resort.Saves)
                order.push_back(save.FilePath.stem().string());
        }
        const std::vector<std::string> expected{ "quicksave_resort-1_1", "quicksave_resort-1_0", "quicksave_lab-2_0", "quicksave_lab-2_1",
                                                 "quicksave_0" };
        EXPECT_EQ(order, expected);

        // Two saves of the same second: the file written last is the newer one.
        std::vector<SaveFileInfo> tied{ Save("quicksave_resort-1_0", 500), Save("quicksave_resort-1_1", 500) };
        const auto now = std::filesystem::file_time_type::clock::now();
        tied[0].WrittenAt = now - std::chrono::milliseconds(200);
        tied[1].WrittenAt = now;
        const auto resorts = ResortSaves::ByResort(std::move(tied));
        ASSERT_EQ(resorts.size(), 1u);
        EXPECT_EQ(resorts[0].Saves[0].FilePath.stem().string(), "quicksave_resort-1_1");
    }

    TEST(KestrelResortSaves, AResortSaysWhatItsNewestSaveKnows)
    {
        auto newest = Save("quicksave_resort-1_1", 1000); // Another save format: nothing but its file.
        newest.Compatible = false;
        auto middle = Save("save_resort-1_1", 900, "Falkenalm: 14 January 1956, 10:42, 3 lifts: Opening day");
        middle.Metadata.PlaytimeSeconds = 22'800.0f;
        auto oldest = Save("quicksave_resort-1_0", 500, "Falkenalm: 2 January 1956, 08:00, 1 lift");
        oldest.Metadata.PlaytimeSeconds = 60.0f;
        // The same name in another resort stays another resort.
        const auto resorts = ResortSaves::ByResort({ oldest, newest, middle, Save("quicksave_resort-2_0", 400, "Falkenalm: 1 January 1950, 09:00") });
        ASSERT_EQ(resorts.size(), 2u);
        EXPECT_EQ(resorts[0].Id, "resort-1");
        EXPECT_EQ(resorts[0].Name, "Falkenalm");
        EXPECT_EQ(resorts[0].State, "14 January 1956, 10:42, 3 lifts");
        EXPECT_FLOAT_EQ(resorts[0].PlayedSeconds, 22'800.0f);
        EXPECT_EQ(resorts[0].Saves.size(), 3u);
        EXPECT_EQ(resorts[1].Id, "resort-2");
        EXPECT_EQ(resorts[1].Name, "Falkenalm");

        // The saves from before the IDs are of any number of games: no state speaks for them all.
        auto early = Save("quicksave_0", 100, "Quick Save");
        early.Metadata.PlaytimeSeconds = 500.0f;
        const auto earlier = ResortSaves::ByResort({ early });
        ASSERT_EQ(earlier.size(), 1u);
        EXPECT_EQ(earlier[0].Name, "Earlier saves");
        EXPECT_EQ(earlier[0].State, "");
        EXPECT_FLOAT_EQ(earlier[0].PlayedSeconds, 0.0f);
    }

    TEST(KestrelResortSaves, TheNamesBeforeOneNewGameAreNeverShown)
    {
        const auto read = [](const std::string& slot, const std::string& text)
        { return ResortSaves::CaptionOf(Save(slot, 1, text)); };
        const auto quick = read("quicksave_sandbox-4_1", "Sandbox 4: 3 January 1950, 09:20, 2 lifts");
        EXPECT_EQ(quick.Resort, "Resort 4");
        EXPECT_EQ(quick.State, "3 January 1950, 09:20, 2 lifts");
        EXPECT_EQ(quick.Name, "");
        const auto lab = read("quicksave_lab-5_0", "First Descent lab 5: 1 January 1950, 08:25");
        EXPECT_EQ(lab.Resort, "Resort 5");
        EXPECT_EQ(lab.State, "1 January 1950, 08:25");
        EXPECT_EQ(read("save_lab-5_1", "First Descent lab 5, 1 January 1950, 08:25").Name, "1 January 1950, 08:25") << "the name the game offered";
        EXPECT_EQ(read("save_sandbox-4_1", "Sandbox 4").Name, "Resort 4");
        // What the player typed stays, also when it holds a colon or another resort's name.
        EXPECT_EQ(read("save_sandbox-4_1", "Before the Zürich lift").Name, "Before the Zürich lift");
        EXPECT_EQ(read("save_sandbox-4_1", "Plan B: two lifts").Name, "Plan B: two lifts");
        EXPECT_EQ(read("save_sandbox-4_1", "Like Sandbox 7, but steeper").Name, "Like Sandbox 7, but steeper");
        // What an old resort saves today.
        const auto today = read("save_sandbox-4_2", ResortSaves::ToDisplayName({ "Resort 4", "4 January 1950, 11:00, 2 lifts", "Second try" }));
        EXPECT_EQ(today.Resort, "Resort 4");
        EXPECT_EQ(today.State, "4 January 1950, 11:00, 2 lifts");
        EXPECT_EQ(today.Name, "Second try");
    }

    TEST(KestrelResortSaves, ACaptionReadsBackWhatWasWritten)
    {
        using ResortSaves::Caption;
        const std::vector<std::pair<std::string, Caption>> captions{
            { "quicksave_resort-4_0", { "Falkenalm", "3 January 1950, 09:20", "" } },
            { "quicksave_resort-4_0", { "Falkenalm", "", "" } },
            { "save_resort-4_1", { "Falkenalm", "3 January 1950, 09:20", "Opening day" } },
            { "save_resort-4_1", { "Falkenalm", "", "a: b: c" } },
        };
        for (const auto& [slot, caption] : captions)
        {
            const std::string text = ResortSaves::ToDisplayName(caption);
            const auto read = ResortSaves::CaptionOf(Save(slot, 1, text));
            EXPECT_EQ(read.Resort, caption.Resort) << text;
            EXPECT_EQ(read.State, caption.State) << text;
            EXPECT_EQ(read.Name, caption.Name) << text;
        }
        // A colon would end the name, so none gets into it.
        EXPECT_EQ(ResortSaves::CleanResortName("  Falken: alm\t"), "Falken alm");
        EXPECT_EQ(ResortSaves::CleanResortName(" : "), "");
        EXPECT_EQ(ResortSaves::CleanResortName(std::string(200, 'x')).size(), ResortSaves::kMaxResortNameCharacters);
        // A file can hold anything.
        EXPECT_EQ(ResortSaves::CaptionOf(Save("quicksave_resort-4_0", 1, ": 3 January 1950")).Resort, "Resort 4");
        EXPECT_EQ(ResortSaves::CaptionOf(Save("save_resort-4_1", 1, "just words")).Name, "just words");
    }

    TEST(KestrelResortSaves, TheTimePlayedIsReadableAndSurvivesABrokenFile)
    {
        EXPECT_EQ(ResortSaves::PlayedText(0.0f), "");
        EXPECT_EQ(ResortSaves::PlayedText(30.0f), "less than a minute played");
        EXPECT_EQ(ResortSaves::PlayedText(45.0f * 60.0f), "45 min played");
        EXPECT_EQ(ResortSaves::PlayedText(22'800.0f), "6 h 20 min played");
        EXPECT_EQ(ResortSaves::PlayedText(-5.0f), "");
        EXPECT_EQ(ResortSaves::PlayedText(std::numeric_limits<f32>::quiet_NaN()), "");
        EXPECT_EQ(ResortSaves::PlayedText(std::numeric_limits<f32>::infinity()), "");
        auto broken = Save("quicksave_resort-1_0", 1, "Falkenalm");
        broken.Metadata.PlaytimeSeconds = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FLOAT_EQ(ResortSaves::ByResort({ broken })[0].PlayedSeconds, 0.0f);
        ResortSaves::CurrentResort resort;
        resort.StartNew("Falkenalm");
        resort.AddPlayed(std::numeric_limits<f64>::quiet_NaN());
        resort.AddPlayed(-1.0);
        resort.AddPlayed(2.5);
        EXPECT_FLOAT_EQ(resort.PlayedSeconds(), 2.5f);
    }

    TEST(KestrelResortSaves, TheNoticeSaysSavedOrWhyNotForAFewSeconds)
    {
        using namespace std::chrono_literals;
        SaveNotice notice;
        EXPECT_TRUE(notice.Text().empty());
        const auto saved = notice.Begin("Resort 4");
        EXPECT_TRUE(notice.Saving());
        EXPECT_EQ(notice.Text(), "Saving...");
        EXPECT_EQ(notice.Text(SaveNotice::Clock::now() + 1h), "Saving...") << "a slow disk is still saving";
        EXPECT_EQ(notice.Finished(), 0u);
        saved(SaveLoadResult::Success, "quicksave_resort-4_1");
        EXPECT_FALSE(notice.Saving());
        EXPECT_EQ(notice.Finished(), 1u);
        EXPECT_FALSE(notice.Failed());
        EXPECT_EQ(notice.Text(), "Saved Resort 4.");
        EXPECT_TRUE(notice.Text(SaveNotice::Clock::now() + 6s).empty());

        const auto failed = notice.Begin("Resort 4");
        failed(SaveLoadResult::IOError, "quicksave_resort-4_2");
        EXPECT_TRUE(notice.Failed());
        EXPECT_NE(notice.Text().find("could not be written"), std::string_view::npos) << notice.Text();
        EXPECT_FALSE(notice.Text(SaveNotice::Clock::now() + 6s).empty()) << "a failure stays longer than a success";
    }

    TEST(KestrelResortSaves, ASaveMayFinishAfterItsSession)
    {
        std::optional<SaveNotice> notice{ std::in_place };
        const auto done = notice->Begin("Resort 1");
        notice.reset();
        done(SaveLoadResult::Success, "quicksave_resort-1_0"); // Under ASan: no use after free.
    }
} // namespace Kestrel::Tests
#endif
