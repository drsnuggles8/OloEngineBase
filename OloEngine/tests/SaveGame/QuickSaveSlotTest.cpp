// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include "TestTempDir.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/NamedThreads.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// =============================================================================
// QuickSaveSlotTest: which slot a quick-save and an auto-save go to (#2163, #2164).
// The files on disk decide, so a restart changes nothing: an empty slot first,
// then the oldest save, never the newest. A group has slots of its own.
// =============================================================================

using namespace OloEngine;

namespace
{
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;

    class QuickSaveSlot : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ProjectConfig config;
            config.Name = "quick-save-slot";
            config.AssetDirectory = "Assets";
            Project::NewInMemory(OloEngine::Tests::TempDir("quick-save-slot"), config);
            fs::create_directories(SaveGameManager::GetSaveDirectory());
            m_Scene = Scene::Create();
            m_Scene->SetRenderingEnabled(false);
            m_Scene->CreateEntity("Marker");
        }

        void TearDown() override
        {
            SaveGameManager::SetWriteFailureForTesting({});
            Project::RestoreActive(m_PreviousProject, m_PreviousAssets);
        }

        // A save as the game leaves it, saved `secondsAgo`.
        void WriteSave(const std::string& slot, const i64 secondsAgo, const u32 formatVersion = kSaveGameFormatVersion)
        {
            const std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(*m_Scene);
            ASSERT_FALSE(payload.empty());
            SaveGameHeader header;
            SaveGameManager::StampGameModule(header, *m_Scene);
            header.PayloadUncompressedSize = payload.size();
            header.FormatVersion = formatVersion;
            SaveGameMetadata metadata;
            metadata.DisplayName = "before";
            metadata.TimestampUTC = Now() - secondsAgo;
            ASSERT_TRUE(SaveGameFile::Write(SaveGameManager::GetSaveFilePath(slot), header, metadata, {}, payload));
        }

        [[nodiscard]] static i64 Now()
        {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        [[nodiscard]] static std::string NameOf(const std::string& slot)
        {
            SaveFileInfo info;
            return SaveGameManager::GetSaveInfo(slot, info) ? info.Metadata.DisplayName : std::string("(none)");
        }

        // Saves and waits for the callback, the way a frame loop delivers it.
        template<typename Request>
        std::pair<SaveLoadResult, std::string> Finish(const Request& request)
        {
            auto outcome = std::make_shared<std::optional<std::pair<SaveLoadResult, std::string>>>();
            (void)request([outcome](SaveLoadResult result, const std::string& slot)
                          { *outcome = std::pair{ result, slot }; });
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!*outcome && std::chrono::steady_clock::now() < deadline)
            {
                Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_TRUE(outcome->has_value()) << "the save never reported back";
            return outcome->value_or(std::pair{ SaveLoadResult::Pending, std::string{} });
        }

        std::pair<SaveLoadResult, std::string> QuickSave(const RotatingSaveOptions& options = {})
        {
            return Finish([&](SaveLoadCompletionCallback done)
                          { return SaveGameManager::QuickSave(*m_Scene, {}, std::move(done), options); });
        }

        std::pair<SaveLoadResult, std::string> AutoSave(const RotatingSaveOptions& options = {})
        {
            return Finish([&](SaveLoadCompletionCallback done)
                          { return SaveGameManager::AutoSave(*m_Scene, {}, std::move(done), options); });
        }

        Ref<Scene> m_Scene;

      private:
        Ref<Project> m_PreviousProject = Project::GetActive();
        Ref<AssetManagerBase> m_PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
    };
} // namespace

TEST_F(QuickSaveSlot, TheFirstSaveAfterARestartTakesAnEmptySlotNotTheNewestSave)
{
    // One F5, quit, start again: the counter this replaced began at 0 and overwrote it.
    WriteSave("quicksave_0", 60);
    const auto [result, slot] = QuickSave();
    EXPECT_EQ(result, SaveLoadResult::Success);
    EXPECT_EQ(slot, "quicksave_1");
    EXPECT_EQ(NameOf("quicksave_0"), "before") << "the only save was overwritten";
}

TEST_F(QuickSaveSlot, TheTimePlayedIsInTheSavesMetadata)
{
    const auto played = [](const std::string& slot)
    {
        SaveFileInfo info;
        return SaveGameManager::GetSaveInfo(slot, info) ? info.Metadata.PlaytimeSeconds : -1.0f;
    };
    RotatingSaveOptions options;
    options.Group = "resort-4";
    options.PlaytimeSeconds = 5400.5f;
    EXPECT_EQ(QuickSave(options).first, SaveLoadResult::Success);
    EXPECT_FLOAT_EQ(played("quicksave_resort-4_0"), 5400.5f);
    const auto [result, slot] = Finish([&](SaveLoadCompletionCallback done)
                                       { return SaveGameManager::Save(*m_Scene, "by_name", "By name", {}, std::move(done), 61.0f); });
    EXPECT_EQ(result, SaveLoadResult::Success);
    EXPECT_FLOAT_EQ(played(slot), 61.0f);
    EXPECT_EQ(QuickSave().first, SaveLoadResult::Success);
    EXPECT_FLOAT_EQ(played("quicksave_0"), 0.0f) << "a caller that does not say it";
}

TEST_F(QuickSaveSlot, WithEverySlotFullTheOldestIsReplacedWhereverItIs)
{
    WriteSave("quicksave_0", 60);
    WriteSave("quicksave_1", 3600);
    WriteSave("quicksave_2", 600);
    EXPECT_EQ(QuickSave().second, "quicksave_1");
    EXPECT_EQ(QuickSave().second, "quicksave_2");
    EXPECT_EQ(QuickSave().second, "quicksave_0");
    // All three carry the same second or the next one now: the files' own times order them.
    EXPECT_EQ(QuickSave().second, "quicksave_1");
}

TEST_F(QuickSaveSlot, ASaveOfAnotherFormatIsReplacedFirstAndKeepsACopy)
{
    WriteSave("quicksave_0", 600);
    WriteSave("quicksave_1", 60);
    WriteSave("quicksave_2", 30, kSaveGameFormatVersion - 1);
    EXPECT_EQ(QuickSave().second, "quicksave_2");
    EXPECT_FALSE(fs::is_empty(SaveGameManager::GetSaveDirectory() / "Incompatible"));
    EXPECT_EQ(NameOf("quicksave_0"), "before");
    EXPECT_EQ(NameOf("quicksave_1"), "before");
}

TEST_F(QuickSaveSlot, AFileThatCannotBeCopiedAsideKeepsItsSlotAndTheNextOldestIsUsed)
{
    WriteSave("quicksave_0", 600);
    WriteSave("quicksave_1", 60);
    WriteSave("quicksave_2", 30, kSaveGameFormatVersion - 1);
    std::ofstream(SaveGameManager::GetSaveDirectory() / "Incompatible") << "not a directory";
    EXPECT_EQ(QuickSave().second, "quicksave_0");
    EXPECT_EQ(NameOf("quicksave_1"), "before") << "the newest loadable save was overwritten";
}

TEST_F(QuickSaveSlot, AGroupRotatesOverItsOwnSlotsAndLeavesEveryOtherGroupAlone)
{
    WriteSave("quicksave_0", 60);
    WriteSave("quicksave_sandbox-1_0", 7200);
    const RotatingSaveOptions options{ "sandbox-2", "Sandbox 2" };
    EXPECT_EQ(QuickSave(options).second, "quicksave_sandbox-2_0");
    EXPECT_EQ(QuickSave(options).second, "quicksave_sandbox-2_1");
    EXPECT_EQ(QuickSave(options).second, "quicksave_sandbox-2_2");
    EXPECT_EQ(QuickSave(options).second, "quicksave_sandbox-2_0");
    EXPECT_EQ(NameOf("quicksave_0"), "before");
    EXPECT_EQ(NameOf("quicksave_sandbox-1_0"), "before");
    EXPECT_EQ(NameOf("quicksave_sandbox-2_0"), "Sandbox 2");

    EXPECT_EQ(SaveGameManager::RotatingSaveGroupOf("quicksave_sandbox-2_1"), "sandbox-2");
    EXPECT_EQ(SaveGameManager::RotatingSaveGroupOf("quicksave_1"), "");
    EXPECT_EQ(SaveGameManager::RotatingSaveGroupOf("my_save_1"), "");
}

TEST_F(QuickSaveSlot, AGroupThatIsNoFileNameIsRefusedThroughTheCallback)
{
    const auto [result, slot] = QuickSave({ "../outside", {} });
    EXPECT_EQ(result, SaveLoadResult::InvalidInput);
}

TEST_F(QuickSaveSlot, QuickLoadFindsTheNewestSaveOfAnyGroup)
{
    WriteSave("quicksave_0", 600);
    m_Scene->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x = 7.0f;
    WriteSave("quicksave_sandbox-3_1", 60);
    Ref<Scene> target = Scene::Create();
    target->SetRenderingEnabled(false);
    ASSERT_EQ(SaveGameManager::QuickLoad(*target), SaveLoadResult::Success);
    EXPECT_FLOAT_EQ(target->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x, 7.0f);
}

TEST_F(QuickSaveSlot, OfTwoSavesInOneSecondTheOneWrittenLastIsTheNewest)
{
    // The header counts whole seconds, so both say the same time.
    m_Scene->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x = 1.0f;
    WriteSave("quicksave_1", 60);
    m_Scene->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x = 2.0f;
    WriteSave("quicksave_0", 60);
    SaveFileInfo first;
    SaveFileInfo second;
    ASSERT_TRUE(SaveGameManager::GetSaveInfo("quicksave_1", first));
    ASSERT_TRUE(SaveGameManager::GetSaveInfo("quicksave_0", second));
    if (first.Metadata.TimestampUTC != second.Metadata.TimestampUTC)
        GTEST_SKIP() << "the second changed between the two saves";
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(second.FilePath, now);
    // Either file can be the later one, whatever order the folder lists them in.
    for (const bool secondIsNewer : { true, false })
    {
        fs::last_write_time(first.FilePath, now + (secondIsNewer ? -200ms : 200ms));
        const auto saves = SaveGameManager::EnumerateSaves();
        ASSERT_EQ(saves.size(), 2u);
        EXPECT_EQ(saves[0].FilePath.stem().string(), secondIsNewer ? "quicksave_0" : "quicksave_1");
        Ref<Scene> target = Scene::Create();
        target->SetRenderingEnabled(false);
        ASSERT_EQ(SaveGameManager::QuickLoad(*target), SaveLoadResult::Success);
        EXPECT_FLOAT_EQ(target->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x, secondIsNewer ? 2.0f : 1.0f);
    }
}

TEST_F(QuickSaveSlot, WithTheClockSetBackEachSaveIsStillTheNewest)
{
    // Saved before the clock was set back an hour: the old saves are in the future now.
    WriteSave("quicksave_0", -3600);
    WriteSave("quicksave_1", -3700);
    WriteSave("quicksave_2", -3800);
    EXPECT_EQ(QuickSave().second, "quicksave_0");
    EXPECT_EQ(QuickSave().second, "quicksave_1") << "the save just made was replaced";
    EXPECT_EQ(QuickSave().second, "quicksave_2");
    const auto newest = SaveGameManager::EnumerateSaves().at(0);
    EXPECT_EQ(newest.FilePath.stem().string(), "quicksave_2");
    EXPECT_GT(newest.Metadata.TimestampUTC, Now() + 3000) << "the stamp keeps the order";
    EXPECT_LE(newest.ShownTimestampUTC(), Now() + 2) << "the player reads when it was saved";
    EXPECT_GT(newest.ShownTimestampUTC(), Now() - 600);
}

TEST_F(QuickSaveSlot, ASaveOverwrittenWithinOneFileTimeIsAnotherSave)
{
    WriteSave("quicksave_0", 60);
    SaveFileInfo listed;
    ASSERT_TRUE(SaveGameManager::GetSaveInfo("quicksave_0", listed));
    EXPECT_TRUE(listed.IsUnchanged());
    const auto enumerated = SaveGameManager::EnumerateSaves().at(0);
    EXPECT_TRUE(enumerated.IsUnchanged());
    m_Scene->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x = 3.0f;
    WriteSave("quicksave_0", 60);
    fs::last_write_time(listed.FilePath, listed.WrittenAt);
    EXPECT_FALSE(listed.IsUnchanged());
    EXPECT_FALSE(enumerated.IsUnchanged());
    fs::remove(listed.FilePath);
    EXPECT_FALSE(listed.IsUnchanged());

    // A save of another format is listed too, and can be deleted.
    WriteSave("quicksave_1", 60, kSaveGameFormatVersion - 1);
    EXPECT_TRUE(SaveGameManager::EnumerateSaves().at(0).IsUnchanged());
}

TEST_F(QuickSaveSlot, ShutdownWaitsForEveryKindOfSave)
{
    SaveGameManager::Initialize();
    EXPECT_EQ(SaveGameManager::Save(*m_Scene, "by_name", "By name"), SaveLoadResult::Pending);
    SaveGameManager::Shutdown();
    EXPECT_EQ(NameOf("by_name"), "By name") << "the process could have ended before the file was written";
}

TEST_F(QuickSaveSlot, AnAutoSaveFollowsTheSameRule)
{
    WriteSave("autosave_0", 60);
    WriteSave("autosave_1", 600);
    const auto autoSave = [&]()
    {
        return Finish([&](SaveLoadCompletionCallback done)
                      { return SaveGameManager::AutoSave(*m_Scene, {}, std::move(done)); })
            .second;
    };
    EXPECT_EQ(autoSave(), "autosave_2");
    EXPECT_EQ(autoSave(), "autosave_1");
}

TEST_F(QuickSaveSlot, AutoSavesRotateOverTheirResortsOwnSlotsAndNeverReplaceAnotherKindOrResort)
{
    WriteSave("quicksave_resort-4_0", 60);
    WriteSave("save_resort-4_1", 7200);
    WriteSave("autosave_resort-5_0", 7200);
    WriteSave("autosave_0", 7200);
    const RotatingSaveOptions options{ "resort-4", "Resort 4" };
    EXPECT_EQ(AutoSave(options).second, "autosave_resort-4_0");
    EXPECT_EQ(AutoSave(options).second, "autosave_resort-4_1");
    EXPECT_EQ(AutoSave(options).second, "autosave_resort-4_2");
    EXPECT_EQ(AutoSave(options).second, "autosave_resort-4_0");
    for (const char* other : { "quicksave_resort-4_0", "save_resort-4_1", "autosave_resort-5_0", "autosave_0" })
        EXPECT_EQ(NameOf(other), "before") << other << " was replaced by an auto-save";
    EXPECT_EQ(NameOf("autosave_resort-4_1"), "Resort 4");
    SaveFileInfo info;
    ASSERT_TRUE(SaveGameManager::GetSaveInfo("autosave_resort-4_1", info));
    EXPECT_EQ(info.Metadata.SlotType, SaveSlotType::AutoSave);

    EXPECT_EQ(SaveGameManager::RotatingSaveGroupOf("autosave_resort-4_2"), "resort-4");
    EXPECT_EQ(SaveGameManager::RotatingSaveGroupOf("autosave_2"), "");
}

TEST_F(QuickSaveSlot, AnAutoSaveThatCannotBeWrittenLeavesEveryEarlierOneLoadable)
{
    const RotatingSaveOptions options{ "resort-4", "Resort 4" };
    for (u32 i = 0; i < 3; ++i)
        ASSERT_EQ(AutoSave(options).first, SaveLoadResult::Success);
    // What a crash in the middle of a write leaves beside the saves.
    std::ofstream(SaveGameManager::GetSaveDirectory() / "autosave_resort-4_0.4711.tmp", std::ios::binary) << "half a save";

    // A full disk: the new file is written and never replaces the old one.
    u32 refused = 0;
    SaveGameManager::SetWriteFailureForTesting([&refused](const fs::path&)
                                               { ++refused; return true; });
    const auto [result, slot] = AutoSave(options);
    SaveGameManager::SetWriteFailureForTesting({});
    EXPECT_EQ(result, SaveLoadResult::IOError) << "the failure must reach the caller, to be shown";
    EXPECT_EQ(refused, 1u);
    for (u32 i = 0; i < 3; ++i)
    {
        const std::string earlier = "autosave_resort-4_" + std::to_string(i);
        EXPECT_TRUE(SaveGameManager::ValidateSave(earlier)) << earlier;
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        EXPECT_EQ(SaveGameManager::Load(*loaded, earlier), SaveLoadResult::Success) << earlier;
    }
    for (const auto& save : SaveGameManager::EnumerateSaves())
        EXPECT_NE(save.FilePath.extension(), ".tmp") << "a crash's leftover is listed as a save";
    // And the next auto-save goes through again, to the oldest slot.
    EXPECT_EQ(AutoSave(options).first, SaveLoadResult::Success);
}
