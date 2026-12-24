// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include "TestTempDir.h"
#include "GameModule/GameModuleTestModule.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

// =============================================================================
// SaveGameIncompatibleSaveTest: a save this build cannot load (another engine
// save format, another game module, another module save version) is refused
// before anything is restored, backed up once to Saves/Incompatible/, listed by
// the load list with its reason, and explained in a message that names the
// versions and the copy (#1755, KESTREL AUD-27 narrowed by D-6: no migrations).
// =============================================================================

using namespace OloEngine;

namespace
{
    namespace fs = std::filesystem;

    struct ScopedProject
    {
        Ref<Project> Previous = Project::GetActive();
        // GetAssetManager asserts when none is installed, the usual state when
        // this suite runs alone.
        Ref<AssetManagerBase> PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
        explicit ScopedProject(const char* name)
        {
            ProjectConfig config;
            config.Name = name;
            config.AssetDirectory = "Assets";
            Root = OloEngine::Tests::TempDir(name);
            Project::NewInMemory(Root, config);
            fs::create_directories(SaveGameManager::GetSaveDirectory());
        }
        ~ScopedProject()
        {
            Project::RestoreActive(Previous, PreviousAssets);
        }
        ScopedProject(const ScopedProject&) = delete;
        ScopedProject& operator=(const ScopedProject&) = delete;
        fs::path Root;
    };

    Ref<Scene> MakeScene(f32 markerX)
    {
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        scene->CreateEntity("Marker").GetComponent<TransformComponent>().Translation.x = markerX;
        return scene;
    }

    [[nodiscard]] f32 MarkerX(Scene& scene)
    {
        const Entity marker = scene.FindEntityByName("Marker");
        return marker ? marker.GetComponent<TransformComponent>().Translation.x : -1.0f;
    }

    // A save as the game writes it, with an optional change to its header.
    void WriteSave(const fs::path& path, Scene& scene, const std::function<void(SaveGameHeader&)>& change = {})
    {
        const std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(payload.empty());
        SaveGameHeader header;
        SaveGameManager::StampGameModule(header, scene);
        header.EntityCount = 1;
        header.PayloadUncompressedSize = payload.size();
        if (change)
            change(header);
        ASSERT_TRUE(SaveGameFile::Write(path, header, SaveGameMetadata{}, {}, payload));
    }

    [[nodiscard]] std::vector<char> Bytes(const fs::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    [[nodiscard]] std::ptrdiff_t FilesIn(const fs::path& directory)
    {
        std::error_code ec;
        if (!fs::is_directory(directory, ec))
            return 0;
        return std::distance(fs::directory_iterator(directory), fs::directory_iterator{});
    }

    [[nodiscard]] const SaveFileInfo* FindSlot(const std::vector<SaveFileInfo>& saves, std::string_view slot)
    {
        const auto it = std::ranges::find_if(saves, [slot](const SaveFileInfo& info)
                                             { return info.FilePath.stem().string() == slot; });
        return it != saves.end() ? &*it : nullptr;
    }
} // namespace

TEST(SaveGameIncompatibleSave, AnotherFormatVersionIsRefusedBackedUpListedAndExplained)
{
    ScopedProject project("incompatible-format");
    Ref<Scene> source = MakeScene(1.0f);
    const u32 older = 67; // the last format before #2193 took 68
    ASSERT_NO_FATAL_FAILURE(WriteSave(SaveGameManager::GetSaveFilePath("older"), *source, [older](SaveGameHeader& header)
                                      { header.FormatVersion = older; }));
    ASSERT_NO_FATAL_FAILURE(WriteSave(SaveGameManager::GetSaveFilePath("current"), *source));

    Ref<Scene> target = MakeScene(5.0f);
    EXPECT_EQ(SaveGameManager::Load(*target, "older"), SaveLoadResult::UnsupportedVersion);
    EXPECT_FLOAT_EQ(MarkerX(*target), 5.0f) << "a refused load changed the world";

    const SaveLoadFailure& failure = SaveGameManager::GetLastLoadFailure();
    EXPECT_EQ(failure.Result, SaveLoadResult::UnsupportedVersion);
    EXPECT_EQ(failure.Slot, "older");
    ASSERT_TRUE(fs::is_regular_file(failure.Backup)) << failure.Message;
    EXPECT_EQ(failure.Backup.parent_path(), SaveGameManager::GetSaveDirectory() / "Incompatible");
    EXPECT_EQ(Bytes(failure.Backup), Bytes(SaveGameManager::GetSaveFilePath("older")));
    EXPECT_NE(failure.Message.find("save format " + std::to_string(older)), std::string::npos) << failure.Message;
    EXPECT_NE(failure.Message.find("loads " + std::to_string(kSaveGameFormatVersion)), std::string::npos) << failure.Message;
    EXPECT_NE(failure.Message.find(failure.Backup.filename().string()), std::string::npos) << failure.Message;

    // The load list shows it, and why, instead of hiding it.
    const auto saves = SaveGameManager::EnumerateSaves();
    const SaveFileInfo* listedOlder = FindSlot(saves, "older");
    ASSERT_NE(listedOlder, nullptr) << "an incompatible save vanished from the load list";
    EXPECT_FALSE(listedOlder->Compatible);
    EXPECT_NE(listedOlder->IncompatibleReason.find(std::to_string(older)), std::string::npos) << listedOlder->IncompatibleReason;
    const SaveFileInfo* listedCurrent = FindSlot(saves, "current");
    ASSERT_NE(listedCurrent, nullptr);
    EXPECT_TRUE(listedCurrent->Compatible);
    EXPECT_TRUE(listedCurrent->IncompatibleReason.empty());
    EXPECT_EQ(FindSlot(saves, failure.Backup.stem().string()), nullptr) << "a backup is listed as a save";

    // Positive control, and a success clears the failure.
    EXPECT_EQ(SaveGameManager::Load(*target, "current"), SaveLoadResult::Success);
    EXPECT_FLOAT_EQ(MarkerX(*target), 1.0f);
    EXPECT_EQ(SaveGameManager::GetLastLoadFailure().Result, SaveLoadResult::Success);
    EXPECT_TRUE(SaveGameManager::GetLastLoadFailure().Message.empty());
}

// The backup that guards a save about to be overwritten: only a file this build
// cannot load is copied, and the same file only once.
TEST(SaveGameIncompatibleSave, OnlyAnUnloadableSaveIsBackedUpAndOnlyOnce)
{
    ScopedProject project("incompatible-backup");
    Ref<Scene> source = MakeScene(1.0f);
    const fs::path current = SaveGameManager::GetSaveFilePath("current");
    const fs::path older = SaveGameManager::GetSaveFilePath("older");
    ASSERT_NO_FATAL_FAILURE(WriteSave(current, *source));
    ASSERT_NO_FATAL_FAILURE(WriteSave(older, *source, [](SaveGameHeader& header)
                                      { header.FormatVersion = kSaveGameFormatVersion + 1; }));
    const fs::path incompatible = SaveGameManager::GetSaveDirectory() / "Incompatible";

    for (const fs::path& needsNone : { current, SaveGameManager::GetSaveFilePath("missing") })
    {
        const SaveBackup none = SaveGameManager::BackUpUnloadableSave(needsNone);
        EXPECT_TRUE(none.Copy.empty()) << needsNone << " was backed up";
        EXPECT_FALSE(none.Failed);
    }
    EXPECT_EQ(FilesIn(incompatible), 0);

    const SaveBackup first = SaveGameManager::BackUpUnloadableSave(older);
    ASSERT_FALSE(first.Failed);
    ASSERT_FALSE(first.Copy.empty());
    EXPECT_EQ(Bytes(first.Copy), Bytes(older));
    EXPECT_EQ(SaveGameManager::BackUpUnloadableSave(older).Copy, first.Copy);
    EXPECT_EQ(FilesIn(incompatible), 1) << "the same file was copied twice";
}

// An existing file at the backup's name is reused only when it is the same
// bytes: a truncated copy (an interrupted earlier backup) is written again, and
// a directory in the way fails the backup instead of passing for one.
TEST(SaveGameIncompatibleSave, ABackupIsReusedOnlyWhenItHoldsTheSameBytes)
{
    ScopedProject project("incompatible-reuse");
    Ref<Scene> source = MakeScene(1.0f);
    const fs::path older = SaveGameManager::GetSaveFilePath("older");
    ASSERT_NO_FATAL_FAILURE(WriteSave(older, *source, [](SaveGameHeader& header)
                                      { header.FormatVersion = kSaveGameFormatVersion - 1; }));
    const std::vector<char> bytes = Bytes(older);
    const fs::path incompatible = SaveGameManager::GetSaveDirectory() / "Incompatible";
    const fs::path copy = incompatible / std::format("older-{:08x}.olosave", Hash::CRC32(bytes.data(), bytes.size()));
    fs::create_directories(incompatible);
    std::ofstream(copy, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size() / 2));

    const SaveBackup rewritten = SaveGameManager::BackUpUnloadableSave(older);
    ASSERT_FALSE(rewritten.Failed);
    EXPECT_EQ(rewritten.Copy, copy);
    EXPECT_EQ(Bytes(copy), bytes) << "a truncated backup was reused";

    fs::remove(copy);
    fs::create_directories(copy);
    EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(older).Failed) << "a directory passed for a backup";
}

// A save whose header and checksum are fine can still fail to load (here its
// payload is cut short). When that refusal could not copy it aside, a later save
// to its slot is refused too, until a copy exists: the header alone does not
// clear it.
TEST(SaveGameIncompatibleSave, ARefusedSaveThatCouldNotBeCopiedIsNotOverwrittenUntilItIs)
{
    ScopedProject project("incompatible-refused");
    Ref<Scene> source = MakeScene(1.0f);
    std::vector<u8> payload = SaveGameSerializer::CaptureSceneState(*source);
    ASSERT_GT(payload.size(), 16u);
    payload.resize(payload.size() - 8);
    SaveGameHeader header;
    SaveGameManager::StampGameModule(header, *source);
    header.PayloadUncompressedSize = payload.size();
    const fs::path broken = SaveGameManager::GetSaveFilePath("broken");
    ASSERT_TRUE(SaveGameFile::Write(broken, header, SaveGameMetadata{}, {}, payload));
    const fs::path incompatible = SaveGameManager::GetSaveDirectory() / "Incompatible";
    std::ofstream(incompatible) << "not a directory";
    const std::vector<char> before = Bytes(broken);

    Ref<Scene> target = MakeScene(5.0f);
    EXPECT_EQ(SaveGameManager::Load(*target, "broken"), SaveLoadResult::SerializationFailed);
    EXPECT_TRUE(SaveGameManager::GetLastLoadFailure().Backup.empty());
    EXPECT_EQ(SaveGameManager::Save(*source, "broken"), SaveLoadResult::IOError) << "the refused save was overwritten without a copy";
    EXPECT_EQ(Bytes(broken), before);
    // Another spelling of the same file ("Saves/../Saves/broken.olosave") is the same file.
    const fs::path sameFile = broken.parent_path() / ".." / broken.parent_path().filename() / broken.filename();
    EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(sameFile).Failed) << "another spelling of the refused file slipped past the guard";

    // Once a copy can be made, the guard lets the slot be replaced.
    fs::remove(incompatible);
    const SaveBackup copied = SaveGameManager::BackUpUnloadableSave(broken);
    ASSERT_FALSE(copied.Failed);
    EXPECT_EQ(Bytes(copied.Copy), before);
    EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(broken).Copy.empty()) << "a loadable-by-header file stayed guarded after its copy";
}

// A slot path that is a directory is not a save: the load reports it, and the
// backup it attempts reads nothing instead of throwing (libstdc++ throws when a
// stream over a directory is iterated).
TEST(SaveGameIncompatibleSave, ASlotThatIsADirectoryIsReportedNotThrown)
{
    ScopedProject project("incompatible-directory");
    fs::create_directories(SaveGameManager::GetSaveFilePath("folder"));
    Ref<Scene> target = MakeScene(5.0f);
    EXPECT_EQ(SaveGameManager::Load(*target, "folder"), SaveLoadResult::CorruptedFile);
    EXPECT_FALSE(SaveGameManager::GetLastLoadFailure().Message.empty());
    EXPECT_FLOAT_EQ(MarkerX(*target), 5.0f);
}

// A save never overwrites a file this build cannot load unless the copy was made:
// with Incompatible/ blocked (a file where the directory goes), the save is refused
// and the old file is left as it was.
TEST(SaveGameIncompatibleSave, ASaveWillNotOverwriteAnUnloadableFileItCouldNotCopy)
{
    ScopedProject project("incompatible-blocked");
    Ref<Scene> source = MakeScene(1.0f);
    const fs::path older = SaveGameManager::GetSaveFilePath("older");
    ASSERT_NO_FATAL_FAILURE(WriteSave(older, *source, [](SaveGameHeader& header)
                                      { header.FormatVersion = kSaveGameFormatVersion - 1; }));
    std::ofstream(SaveGameManager::GetSaveDirectory() / "Incompatible") << "not a directory";
    const std::vector<char> before = Bytes(older);

    EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(older).Failed);
    EXPECT_EQ(SaveGameManager::Save(*source, "older"), SaveLoadResult::IOError);
    EXPECT_EQ(Bytes(older), before) << "the unloadable save was overwritten without a copy";
}

// The header names the game module and its save version, so another module's
// save and another save version are refused before the payload is read.
TEST(SaveGameIncompatibleSave, AnotherGameModuleOrModuleSaveVersionIsRefusedAtTheHeader)
{
    using namespace OloEngine::Tests;
    ScopedProject project("incompatible-module");
    GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModule };
    ASSERT_TRUE(module.IsInstalled());
    Ref<Scene> source = MakeScene(1.0f);
    source->CreateEntity("Counter").AddComponent<GameModuleTestCounter>().Step = 2.0f;
    const u32 version = GameModuleHost::GetActive()->GetSaveVersion();
    ASSERT_NO_FATAL_FAILURE(WriteSave(SaveGameManager::GetSaveFilePath("current"), *source));
    ASSERT_NO_FATAL_FAILURE(WriteSave(SaveGameManager::GetSaveFilePath("newer"), *source, [version](SaveGameHeader& header)
                                      { header.GameModuleSaveVersion = version + 1; }));
    ASSERT_NO_FATAL_FAILURE(WriteSave(SaveGameManager::GetSaveFilePath("other_game"), *source, [](SaveGameHeader& header)
                                      { header.GameModuleHash = Hash::GenerateFNVHash("OtherGame"); }));

    Ref<Scene> target = MakeScene(5.0f);
    EXPECT_EQ(SaveGameManager::Load(*target, "newer"), SaveLoadResult::UnsupportedVersion);
    EXPECT_FLOAT_EQ(MarkerX(*target), 5.0f);
    const std::string& message = SaveGameManager::GetLastLoadFailure().Message;
    EXPECT_NE(message.find(std::string(kTestGameModule)), std::string::npos) << message;
    EXPECT_NE(message.find("save version " + std::to_string(version + 1)), std::string::npos) << message;
    EXPECT_NE(message.find("loads " + std::to_string(version)), std::string::npos) << message;

    EXPECT_EQ(SaveGameManager::Load(*target, "other_game"), SaveLoadResult::UnsupportedVersion);
    EXPECT_FLOAT_EQ(MarkerX(*target), 5.0f);
    EXPECT_NE(SaveGameManager::GetLastLoadFailure().Message.find("another game"), std::string::npos)
        << SaveGameManager::GetLastLoadFailure().Message;

    const auto saves = SaveGameManager::EnumerateSaves();
    for (const char* slot : { "newer", "other_game" })
    {
        const SaveFileInfo* listed = FindSlot(saves, slot);
        ASSERT_NE(listed, nullptr) << slot;
        EXPECT_FALSE(listed->Compatible) << slot;
    }

    EXPECT_EQ(SaveGameManager::Load(*target, "current"), SaveLoadResult::Success) << "positive control";
    EXPECT_FLOAT_EQ(MarkerX(*target), 1.0f);
}
