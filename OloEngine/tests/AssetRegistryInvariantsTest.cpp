// =============================================================================
// AssetRegistryInvariantsTest.cpp
//
// Catches subtle bugs in `AssetRegistry`'s Add/Remove/Update path that
// surface as "the editor's asset panel shows the file but `GetAsset(path)`
// returns null" — the registry's two indices (handle→metadata and
// path→metadata) drift out of sync because a code path updated one but
// not the other.
//
// What this exercises
// -------------------
//   For each public mutation method (`AddAsset`, `RemoveAsset`,
//   `UpdateMetadata`, `Clear`, `GenerateHandle`), build a scenario and
//   assert all derived query methods (`Exists(handle)`,
//   `Exists(path)`, `GetMetadata(handle)`, `GetMetadata(path)`,
//   `GetHandleFromPath`, `GetAssetsOfType`, `GetAssetCount`) return
//   results consistent with the mutation.
//
// Why this isn't covered already
// ------------------------------
//   `AssetCreationTest.cpp` exercises constructing individual asset
//   types (MeshColliderAsset, ScriptFileAsset, …) but doesn't go
//   through the registry's bookkeeping. The
//   `SandboxAssetRegistryDeserialisesAndPathsResolve` test reads the
//   on-disk .oar but doesn't mutate it. This file covers the in-memory
//   mutation path.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/AssetMetadata.h"
#include "OloEngine/Project/Project.h"

#include "TestTempDir.h"
#include "TestAsyncLoadHooks.h"
#include "TestPaths.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        AssetMetadata MakeMetadata(AssetHandle handle, AssetType type, const char* path)
        {
            return AssetMetadata{ handle, type, std::filesystem::path{ path } };
        }

        // Unloads the active project on every exit path, a failed ASSERT included, so a
        // failing case does not leave its temp project active for the cases after it.
        struct ProjectScope
        {
            ~ProjectScope()
            {
                Project::Unload();
            }
        };

        std::vector<char> ReadAllBytes(const std::filesystem::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
            {
                // Two missing files compare equal; a byte comparison must not pass on that.
                ADD_FAILURE() << "cannot read " << path.string();
                return {};
            }
            return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }

        // A directory link at `link` to `target`: a symbolic link where the host allows one, else
        // (Windows without the privilege) a junction, which any user may create. False when neither.
        bool MakeDirectoryLink(const std::filesystem::path& target, const std::filesystem::path& link)
        {
            std::error_code ec;
            std::filesystem::create_directory_symlink(target, link, ec);
            if (!ec)
                return true;
#ifdef _WIN32
            const std::string command = "mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul 2>&1";
            return std::system(command.c_str()) == 0;
#else
            return false;
#endif
        }
    } // namespace

    TEST(AssetRegistryInvariants, OutgoingAssetManagerSavesOnlyItsOwnRegistry)
    {
        ProjectScope projectScope;
        const auto outgoing = TempDir("outgoing-project");
        const auto incoming = TempDir("incoming-project");
        std::filesystem::create_directories(outgoing / "Assets");
        std::filesystem::create_directories(incoming / "Assets");
        ASSERT_TRUE(std::ofstream(outgoing / "Assets" / "Outgoing.cs").good());

        const auto incomingRegistryPath = incoming / "AssetRegistry.oar";
        AssetRegistry incomingRegistry;
        incomingRegistry.AddAsset(MakeMetadata(AssetHandle{ 42 }, AssetType::ScriptFile, "Assets/Incoming.cs"));
        ASSERT_TRUE(incomingRegistry.Serialize(incomingRegistryPath));
        const auto incomingBefore = ReadAllBytes(incomingRegistryPath);

        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(outgoing, config);
        auto manager = Ref<EditorAssetManager>::Create();
        manager->Initialize(false);
        Project::SetAssetManager(manager);
        const auto outgoingRegistryPath = outgoing / "AssetRegistry.oar";
        const auto outgoingBefore = ReadAllBytes(outgoingRegistryPath);

        Project::NewInMemory(incoming, config);
        manager->Shutdown();

        EXPECT_EQ(ReadAllBytes(outgoingRegistryPath), outgoingBefore);
        EXPECT_EQ(ReadAllBytes(incomingRegistryPath), incomingBefore);
    }

    // dotnet build writes generated sources into obj/ beside the .csproj (#1753):
    // they are build products, not assets, and Build Game logged "declares no
    // class" errors for each one it found in the registry.
    TEST(AssetRegistryInvariants, TheScanSkipsMsBuildOutputBesideACsproj)
    {
        ProjectScope projectScope;
        const auto root = TempDir("msbuild-project");
        const auto scripts = root / "Assets" / "Scripts";
        std::filesystem::create_directories(scripts / "Source");
        std::filesystem::create_directories(scripts / "obj" / "Debug");
        std::filesystem::create_directories(root / "Assets" / "Art" / "obj");
        ASSERT_TRUE(std::ofstream(scripts / "Game.csproj").good());
        ASSERT_TRUE(std::ofstream(scripts / "Source" / "Real.cs").good());
        ASSERT_TRUE(std::ofstream(scripts / "obj" / "Debug" / "Game.AssemblyInfo.cs").good());
        ASSERT_TRUE(std::ofstream(root / "Assets" / "Art" / "obj" / "Kept.cs").good());

        ProjectConfig config;
        config.AssetDirectory = "Assets";
        Project::NewInMemory(root, config);
        auto manager = Ref<EditorAssetManager>::Create();
        manager->Initialize(false);
        Project::SetAssetManager(manager);

        EXPECT_NE(static_cast<u64>(manager->GetAssetHandleFromFilePath("Assets/Scripts/Source/Real.cs")), 0u);
        EXPECT_EQ(static_cast<u64>(manager->GetAssetHandleFromFilePath("Assets/Scripts/obj/Debug/Game.AssemblyInfo.cs")), 0u)
            << "generated MSBuild output must not be registered";
        EXPECT_NE(static_cast<u64>(manager->GetAssetHandleFromFilePath("Assets/Art/obj/Kept.cs")), 0u)
            << "a folder named obj with no .csproj beside it is ordinary content";
        manager->Shutdown();
    }

    TEST(EditorAssetSystemTest, ShutdownDrainsAQueuedLoadBeforeReturning)
    {
        EnsureTaskSchedulerStarted();
        const u32 workerCount = LowLevelTasks::FScheduler::Get().GetNumWorkers();
        ASSERT_GT(workerCount, 0u);

        struct WorkerGate
        {
            Signal AllParked;
            Signal Release;
            std::atomic<u32> Parked{ 0 };
            std::atomic<bool> TimedOut{ false };
        };
        const auto gate = std::make_shared<WorkerGate>();
        TArray<Tasks::FTask> blockers;
        for (u32 worker = 0; worker < workerCount; ++worker)
        {
            blockers.Add(Tasks::Launch("Park editor asset test worker", [gate, workerCount]()
                                       {
                if (gate->Parked.fetch_add(1) + 1 == workerCount)
                    gate->AllParked.Set();
                if (!gate->Release.WaitFor())
                    gate->TimedOut.store(true); }, Tasks::ETaskPriority::High));
        }

        // Park real workers so the load stays queued until shutdown retracts it.
        const bool allParked = gate->AllParked.WaitFor();
        EditorAssetSystem system;
        if (allParked)
            system.QueueAssetLoad({ AssetHandle{ 42 }, AssetType::Texture2D, TempFile("queued.png") });
        const auto before = system.GetQueueLength();
        system.StopAndWait();
        const auto after = system.GetQueueLength();

        gate->Release.Set();
        for (auto& blocker : blockers)
            blocker.Wait();

        ASSERT_TRUE(allParked);
        EXPECT_FALSE(gate->TimedOut.load());
        EXPECT_EQ(before, 1u);
        EXPECT_EQ(after, 0u);
    }

    // -------------------------------------------------------------------------
    // AddAsset → both indices updated, all query methods agree.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, AddAssetMakesBothIndicesAgree)
    {
        AssetRegistry registry;
        EXPECT_EQ(registry.GetAssetCount(), 0u);

        const AssetHandle h{ 12345ULL };
        const std::filesystem::path p{ "Assets/Textures/Foo.png" };
        registry.AddAsset(MakeMetadata(h, AssetType::Texture2D, "Assets/Textures/Foo.png"));

        EXPECT_EQ(registry.GetAssetCount(), 1u);
        EXPECT_TRUE(registry.Exists(h));
        EXPECT_TRUE(registry.Exists(p));
        EXPECT_EQ(static_cast<u64>(registry.GetHandleFromPath(p)), static_cast<u64>(h));
        EXPECT_EQ(registry.GetMetadata(h).FilePath, p);
        EXPECT_EQ(static_cast<u64>(registry.GetMetadata(p).Handle), static_cast<u64>(h));
    }

    // -------------------------------------------------------------------------
    // RemoveAsset → both indices clean up.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, RemoveAssetClearsBothIndices)
    {
        AssetRegistry registry;
        const AssetHandle h{ 67890ULL };
        const std::filesystem::path p{ "Assets/Meshes/Bar.olomesh" };
        registry.AddAsset(MakeMetadata(h, AssetType::Mesh, "Assets/Meshes/Bar.olomesh"));
        ASSERT_TRUE(registry.Exists(h));

        EXPECT_TRUE(registry.RemoveAsset(h));
        EXPECT_FALSE(registry.Exists(h));
        EXPECT_FALSE(registry.Exists(p));
        EXPECT_EQ(static_cast<u64>(registry.GetHandleFromPath(p)), 0u);
        EXPECT_EQ(registry.GetAssetCount(), 0u);

        // Removing again is a no-op (the bool return tells you it
        // wasn't there). Notably: it doesn't crash.
        EXPECT_FALSE(registry.RemoveAsset(h));
    }

    // -------------------------------------------------------------------------
    // UpdateMetadata → handle preserved, but new path/type take effect
    // in both indices.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, UpdateMetadataKeepsHandleSwapsPath)
    {
        AssetRegistry registry;
        const AssetHandle h{ 1111ULL };
        const std::filesystem::path oldPath{ "Assets/Old/File.olomesh" };
        const std::filesystem::path newPath{ "Assets/New/File.olomesh" };
        registry.AddAsset(MakeMetadata(h, AssetType::Mesh, "Assets/Old/File.olomesh"));

        AssetMetadata updated{ h, AssetType::Mesh, newPath };
        registry.UpdateMetadata(h, updated);

        EXPECT_EQ(registry.GetAssetCount(), 1u);
        EXPECT_TRUE(registry.Exists(h));
        EXPECT_TRUE(registry.Exists(newPath));
        EXPECT_FALSE(registry.Exists(oldPath))
            << "Old path is still indexed after UpdateMetadata — the path index "
               "would resolve a stale GUID for any caller still using oldPath.";
        EXPECT_EQ(registry.GetMetadata(h).FilePath, newPath);
        EXPECT_EQ(static_cast<u64>(registry.GetHandleFromPath(newPath)), static_cast<u64>(h));
        EXPECT_EQ(static_cast<u64>(registry.GetHandleFromPath(oldPath)), 0u);
    }

    // -------------------------------------------------------------------------
    // Clear → empty registry, no stale entries.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, ClearEmptiesEverything)
    {
        AssetRegistry registry;
        registry.AddAsset(MakeMetadata(AssetHandle{ 1ULL }, AssetType::Texture2D, "a.png"));
        registry.AddAsset(MakeMetadata(AssetHandle{ 2ULL }, AssetType::Mesh, "b.olomesh"));
        registry.AddAsset(MakeMetadata(AssetHandle{ 3ULL }, AssetType::Scene, "c.olo"));
        ASSERT_EQ(registry.GetAssetCount(), 3u);

        registry.Clear();
        EXPECT_EQ(registry.GetAssetCount(), 0u);
        EXPECT_FALSE(registry.Exists(AssetHandle{ 1ULL }));
        EXPECT_FALSE(registry.Exists(AssetHandle{ 2ULL }));
        EXPECT_FALSE(registry.Exists(AssetHandle{ 3ULL }));
        EXPECT_FALSE(registry.Exists(std::filesystem::path{ "a.png" }));
    }

    // -------------------------------------------------------------------------
    // GenerateHandle → always non-zero (zero is the "uninitialised"
    // sentinel) and unique across consecutive calls.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, GenerateHandleProducesUniqueNonZeroHandles)
    {
        AssetRegistry registry;
        constexpr u32 kCount = 32;
        std::vector<AssetHandle> generated;
        generated.reserve(kCount);
        for (u32 i = 0; i < kCount; ++i)
        {
            AssetHandle h = registry.GenerateHandle();
            EXPECT_NE(static_cast<u64>(h), 0u)
                << "GenerateHandle returned 0 — reserved as the 'uninitialised' sentinel.";
            generated.push_back(h);
        }
        // Pairwise uniqueness.
        for (sizet i = 0; i < generated.size(); ++i)
            for (sizet j = i + 1; j < generated.size(); ++j)
                EXPECT_NE(static_cast<u64>(generated[i]), static_cast<u64>(generated[j]))
                    << "GenerateHandle returned a duplicate at indices "
                    << i << " and " << j;
    }

    // -------------------------------------------------------------------------
    // GetAssetsOfType — type filter works AFTER mutations.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, GetAssetsOfTypeFiltersAcrossMutations)
    {
        AssetRegistry registry;
        registry.AddAsset(MakeMetadata(AssetHandle{ 10ULL }, AssetType::Texture2D, "t1.png"));
        registry.AddAsset(MakeMetadata(AssetHandle{ 20ULL }, AssetType::Texture2D, "t2.png"));
        registry.AddAsset(MakeMetadata(AssetHandle{ 30ULL }, AssetType::Mesh, "m1.olomesh"));

        auto textures = registry.GetAssetsOfType(AssetType::Texture2D);
        EXPECT_EQ(textures.size(), 2u);
        auto meshes = registry.GetAssetsOfType(AssetType::Mesh);
        EXPECT_EQ(meshes.size(), 1u);

        // After removing one texture, the type-filtered count must
        // reflect the change immediately.
        registry.RemoveAsset(AssetHandle{ 10ULL });
        textures = registry.GetAssetsOfType(AssetType::Texture2D);
        EXPECT_EQ(textures.size(), 1u);
        EXPECT_EQ(static_cast<u64>(textures.front().Handle), 20ULL);
    }

    // -------------------------------------------------------------------------
    // The registry KEY itself (issue #1098).
    //
    // EditorAssetManager stores every asset under a path relative to the project
    // root, and computes it with std::filesystem::relative — which returns an
    // EMPTY path, not an error, when no relative path exists. On Windows that is
    // any file on a different drive from the project: a project on D: and a
    // texture on C: have no common root to be relative to.
    //
    // An empty key is silent at every consumer. GetHandleFromPath never matches
    // it, so a fresh handle is minted per import; the readers all spell
    // `projectDir / key`, and `dir / ""` is the DIRECTORY, so the loader is asked
    // to read pixels out of a folder and substitutes a placeholder whose
    // GetPath() is empty; SceneSerializer round-trips that empty path into the
    // scene, and the NEXT load drops the reference entirely. That is exactly the
    // two-different-sentinels failure #1098 reported
    // ("" then "<null texture ref>").
    //
    // Pure and lexical, so the drive-crossing case needs no second volume.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryKey, ProjectRelativeWhenARelativePathExists)
    {
        const auto key = EditorAssetManager::MakeRegistryKey(
            std::filesystem::path{ "C:/proj/Assets/Textures/Foo.png" },
            std::filesystem::path{ "C:/proj" });
        EXPECT_EQ(key.generic_string(), "Assets/Textures/Foo.png");
    }

    TEST(AssetRegistryKey, NeverEmptyForAFileWithNoRelativePathToTheProject)
    {
#ifdef OLO_PLATFORM_WINDOWS
        // Two different drive roots: there is no relative path between them.
        const std::filesystem::path file{ "C:/elsewhere/Textures/Foo.png" };
        const auto key = EditorAssetManager::MakeRegistryKey(file, std::filesystem::path{ "D:/proj" });

        ASSERT_FALSE(key.empty())
            << "an empty registry key resolves to the PROJECT DIRECTORY at every reader "
               "(`projectDir / \"\"`), so the asset loads as a folder and its path round-trips "
               "as empty — issue #1098";
        EXPECT_TRUE(key.is_absolute())
            << "with no relative spelling available the absolute path is the only correct key: "
               "`projectDir / absolute` yields the absolute path unchanged at every reader";
        EXPECT_EQ(key.filename().generic_string(), "Foo.png");
#else
        GTEST_SKIP() << "POSIX has a single filesystem root, so every pair of paths has a "
                        "relative spelling and this case cannot be constructed.";
#endif
    }

    TEST(AssetRegistryKey, EmptyProjectPathLeavesTheInputAlone)
    {
        const std::filesystem::path file{ "Assets/Textures/Foo.png" };
        EXPECT_EQ(EditorAssetManager::MakeRegistryKey(file, {}), file);
    }

    // -------------------------------------------------------------------------
    // The .oar reader accepts exactly AssetRegistry::FileVersion. A file of any
    // other version is rejected (and leaves the registry empty), never read with
    // a guessed layout.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, DeserializeRejectsAnotherFileVersion)
    {
        const std::filesystem::path oar = TempDir() / "AssetRegistry.oar";

        AssetRegistry written;
        written.AddAsset(MakeMetadata(AssetHandle{ 424242ULL }, AssetType::Texture2D, "Assets/Textures/Foo.png"));
        ASSERT_TRUE(written.Serialize(oar));

        AssetRegistry current;
        ASSERT_TRUE(current.Deserialize(oar)) << "positive control: the current version loads";
        EXPECT_EQ(current.GetAssetCount(), 1u);

        for (const u32 otherVersion : { AssetRegistry::FileVersion - 1, AssetRegistry::FileVersion + 1 })
        {
            {
                std::fstream file(oar, std::ios::binary | std::ios::in | std::ios::out);
                ASSERT_TRUE(file.is_open());
                file.seekp(0); // the version is the file's first u32
                file.write(reinterpret_cast<const char*>(&otherVersion), sizeof(otherVersion));
            }
            AssetRegistry rejected;
            EXPECT_FALSE(rejected.Deserialize(oar)) << "version " << otherVersion;
            EXPECT_EQ(rejected.GetAssetCount(), 0u);
        }
    }

    // -------------------------------------------------------------------------
    // AssetStatus is this process's load state, not part of the file (#1644): a
    // registry whose entries were loaded (or failed) writes the same bytes as one
    // nothing touched, so a session that loads assets does not rewrite the
    // git-tracked .oar, and every entry reads back as not loaded.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, SerializeDoesNotPersistTheRuntimeLoadStatus)
    {
        const std::filesystem::path untouchedOar = TempDir() / "Untouched.oar";
        const std::filesystem::path loadedOar = TempDir() / "Loaded.oar";
        const AssetHandle loadedHandle{ 424242ULL };
        const AssetHandle failedHandle{ 434343ULL };

        AssetRegistry untouched;
        untouched.AddAsset(MakeMetadata(loadedHandle, AssetType::Texture2D, "Assets/Textures/Foo.png"));
        untouched.AddAsset(MakeMetadata(failedHandle, AssetType::Mesh, "Assets/Meshes/Bar.obj"));
        ASSERT_TRUE(untouched.Serialize(untouchedOar));

        AssetRegistry loaded;
        AssetMetadata loadedEntry = MakeMetadata(loadedHandle, AssetType::Texture2D, "Assets/Textures/Foo.png");
        loadedEntry.Status = AssetStatus::Loaded;
        AssetMetadata failedEntry = MakeMetadata(failedHandle, AssetType::Mesh, "Assets/Meshes/Bar.obj");
        failedEntry.Status = AssetStatus::Failed;
        loaded.AddAsset(loadedEntry);
        loaded.AddAsset(failedEntry);
        ASSERT_TRUE(loaded.Serialize(loadedOar));

        EXPECT_EQ(ReadAllBytes(loadedOar), ReadAllBytes(untouchedOar)) << "the load status changed the file's bytes";

        AssetRegistry reread;
        ASSERT_TRUE(reread.Deserialize(loadedOar));
        ASSERT_EQ(reread.GetAssetCount(), 2u);
        for (const AssetHandle handle : { loadedHandle, failedHandle })
        {
            const AssetMetadata metadata = reread.GetMetadata(handle);
            EXPECT_TRUE(metadata.IsNotLoaded()) << static_cast<u64>(handle) << " read back as "
                                                << AssetStatusUtils::AssetStatusToString(metadata.Status);
        }
    }

    // -------------------------------------------------------------------------
    // The file's bytes depend on the entries, not on the order they were added:
    // a session that rebuilt the same registry in another order (a rescan, a
    // pack-delivery test) rewrote the git-tracked .oar with every entry moved.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, SerializeWritesTheSameBytesWhateverTheInsertionOrder)
    {
        std::vector<AssetMetadata> entries;
        for (u64 i = 0; i < 64; ++i)
        {
            const std::string path = "Assets/Textures/T" + std::to_string(i) + ".png";
            entries.push_back(MakeMetadata(AssetHandle{ 0x9E3779B97F4A7C15ULL * (i + 1) }, AssetType::Texture2D, path.c_str()));
        }

        const std::filesystem::path forwardOar = TempDir() / "Forward.oar";
        const std::filesystem::path reversedOar = TempDir() / "Reversed.oar";
        {
            AssetRegistry forward;
            for (const AssetMetadata& m : entries)
                forward.AddAsset(m);
            ASSERT_TRUE(forward.Serialize(forwardOar));
        }
        {
            AssetRegistry reversed;
            for (auto it = entries.rbegin(); it != entries.rend(); ++it)
                reversed.AddAsset(*it);
            ASSERT_TRUE(reversed.Serialize(reversedOar));
        }

        EXPECT_EQ(ReadAllBytes(forwardOar), ReadAllBytes(reversedOar)) << "the insertion order reached the file";
    }

    // -------------------------------------------------------------------------
    // A hot-reload refreshes the entry's LastWriteTime in memory and does not
    // re-save the registry: the .oar stores neither the timestamp nor the load
    // status (#1644), so the save only rewrote identical bytes. And it updates
    // only the timestamp: writing back the copy taken before the load undid the
    // Failed status a reload that fell back to a placeholder had just set.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, HotReloadNeitherSavesTheRegistryNorRevertsTheStatusItSet)
    {
        const std::filesystem::path root = TempDir("reload-oar");
        std::error_code ec;
        std::filesystem::create_directories(root / "Assets", ec);
        ASSERT_FALSE(ec) << ec.message();
        {
            std::ofstream project(root / "Test.oloproj");
            project << "Project:\n"
                       "  Name: ReloadOar\n"
                       "  StartScene: \"\"\n"
                       "  AssetDirectory: \"Assets\"\n"
                       "  ScriptModulePath: \"\"\n";
        }
        const std::filesystem::path profile = root / "Assets" / "DogGum.oloskin";
        std::filesystem::copy_file(std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "SandboxProject" / "Assets" / "Materials" / "DogGum.oloskin",
                                   profile, ec);
        ASSERT_FALSE(ec) << ec.message();

        ASSERT_TRUE(Project::Load(root / "Test.oloproj"));
        const ProjectScope projectScope;
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(/*startFileWatcher=*/false);
            const AssetHandle handle = manager->ImportAsset(profile);
            ASSERT_NE(static_cast<u64>(handle), 0u);
            ASSERT_TRUE(manager->SerializeAssetRegistry());
            ASSERT_TRUE(manager->GetAsset(handle));

            const std::filesystem::path oar = Project::GetAssetRegistryPath();
            const std::vector<char> savedBytes = ReadAllBytes(oar);
            const auto savedTime = std::filesystem::last_write_time(oar);

            EXPECT_TRUE(manager->ReloadData(handle));
            EXPECT_EQ(ReadAllBytes(oar), savedBytes);
            EXPECT_EQ(std::filesystem::last_write_time(oar), savedTime) << "a hot-reload re-saved the registry";
            EXPECT_EQ(manager->GetMetadata(handle).LastWriteTime, std::filesystem::last_write_time(profile))
                << "the reload did not refresh the timestamp the file watcher compares";

            std::ofstream(profile, std::ios::trunc) << "not: [a skin profile";
            EXPECT_TRUE(manager->ReloadData(handle)) << "a failed load falls back to a placeholder";
            EXPECT_EQ(manager->GetMetadata(handle).Status, AssetStatus::Failed)
                << "the reload wrote back the status it read before loading";

            std::filesystem::copy_file(std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "SandboxProject" / "Assets" / "Materials" / "DogGum.oloskin",
                                       profile, std::filesystem::copy_options::overwrite_existing, ec);
            ASSERT_FALSE(ec) << ec.message();
            EXPECT_TRUE(manager->ReloadData(handle));
            EXPECT_EQ(manager->GetMetadata(handle).Status, AssetStatus::Loaded) << "a reload that worked kept Failed";
        }
    }

    // -------------------------------------------------------------------------
    // A reload that fails (placeholder) leaves the entry's LastWriteTime behind,
    // so the file still reads as changed and EnsureCurrent tries again: a file
    // that becomes loadable without its time moving (it was briefly unreadable)
    // is picked up instead of staying on the placeholder. Bounded: after
    // kMaxFailedReloadRetries failures in a row the time is recorded.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, AFailedReloadIsRetriedABoundedNumberOfTimes)
    {
        const std::filesystem::path root = TempDir("reload-retry");
        std::error_code ec;
        std::filesystem::create_directories(root / "Assets", ec);
        ASSERT_FALSE(ec) << ec.message();
        {
            std::ofstream project(root / "Test.oloproj");
            project << "Project:\n"
                       "  Name: ReloadRetry\n"
                       "  StartScene: \"\"\n"
                       "  AssetDirectory: \"Assets\"\n"
                       "  ScriptModulePath: \"\"\n";
        }
        const std::filesystem::path source = std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "SandboxProject" / "Assets" / "Materials" / "DogGum.oloskin";
        const std::filesystem::path profile = root / "Assets" / "DogGum.oloskin";
        std::filesystem::copy_file(source, profile, ec);
        ASSERT_FALSE(ec) << ec.message();

        ASSERT_TRUE(Project::Load(root / "Test.oloproj"));
        const ProjectScope projectScope;
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(/*startFileWatcher=*/false);
            const AssetHandle handle = manager->ImportAsset(profile);
            ASSERT_NE(static_cast<u64>(handle), 0u);
            ASSERT_TRUE(manager->GetAsset(handle));
            const auto loadedTime = manager->GetMetadata(handle).LastWriteTime;

            // Broken, at a time after the one recorded.
            std::ofstream(profile, std::ios::trunc) << "not: [a skin profile";
            const auto brokenTime = loadedTime + std::chrono::seconds(5);
            std::filesystem::last_write_time(profile, brokenTime, ec);
            ASSERT_FALSE(ec) << ec.message();
            EXPECT_TRUE(manager->EnsureCurrent(handle)) << "a failed load falls back to a placeholder";
            EXPECT_EQ(manager->GetMetadata(handle).Status, AssetStatus::Failed);
            EXPECT_EQ(manager->GetMetadata(handle).LastWriteTime, loadedTime) << "a failed reload recorded the file's time";

            // Fixed, at the same time: only a retry can see it.
            std::filesystem::copy_file(source, profile, std::filesystem::copy_options::overwrite_existing, ec);
            ASSERT_FALSE(ec) << ec.message();
            std::filesystem::last_write_time(profile, brokenTime, ec);
            ASSERT_FALSE(ec) << ec.message();
            ASSERT_EQ(std::filesystem::last_write_time(profile), brokenTime);
            EXPECT_TRUE(manager->EnsureCurrent(handle));
            EXPECT_EQ(manager->GetMetadata(handle).Status, AssetStatus::Loaded) << "the retry did not load the fixed file";
            EXPECT_EQ(manager->GetMetadata(handle).LastWriteTime, brokenTime);

            // Broken for good: retried kMaxFailedReloadRetries (3) times, then the
            // time is recorded and the watcher stops.
            std::ofstream(profile, std::ios::trunc) << "not: [a skin profile";
            const auto brokenAgain = brokenTime + std::chrono::seconds(5);
            std::filesystem::last_write_time(profile, brokenAgain, ec);
            ASSERT_FALSE(ec) << ec.message();
            for (int attempt = 1; attempt < 3; ++attempt)
            {
                EXPECT_TRUE(manager->EnsureCurrent(handle));
                EXPECT_EQ(manager->GetMetadata(handle).LastWriteTime, brokenTime) << "attempt " << attempt << " recorded the time";
            }
            EXPECT_TRUE(manager->EnsureCurrent(handle));
            EXPECT_EQ(manager->GetMetadata(handle).LastWriteTime, brokenAgain) << "the third failure stops the retries";
        }
    }

    // -------------------------------------------------------------------------
    // EditorAssetManager::Initialize rebuilds a rejected registry from a rescan
    // with NEW handles. The rejected file is the only record of the handles
    // scenes refer to, so it is moved to AssetRegistry.oar.rejected (replacing
    // an older one) before the rebuilt registry is written, never overwritten.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, InitializeMovesARejectedRegistryAsideBeforeRebuilding)
    {
        const std::filesystem::path root = TempDir("rejected-oar");
        std::error_code ec;
        std::filesystem::create_directories(root / "Assets", ec);
        ASSERT_FALSE(ec) << ec.message();
        {
            std::ofstream project(root / "Test.oloproj");
            project << "Project:\n"
                       "  Name: RejectedOar\n"
                       "  StartScene: \"\"\n"
                       "  AssetDirectory: \"Assets\"\n"
                       "  ScriptModulePath: \"\"\n";
        }

        const std::filesystem::path oar = root / "AssetRegistry.oar";
        const std::filesystem::path rejectedPath = root / "AssetRegistry.oar.rejected";
        {
            AssetRegistry written;
            written.AddAsset(MakeMetadata(AssetHandle{ 424242ULL }, AssetType::Texture2D, "Assets/Textures/Foo.png"));
            ASSERT_TRUE(written.Serialize(oar));
            std::fstream file(oar, std::ios::binary | std::ios::in | std::ios::out);
            ASSERT_TRUE(file.is_open());
            const u32 otherVersion = AssetRegistry::FileVersion + 1;
            file.write(reinterpret_cast<const char*>(&otherVersion), sizeof(otherVersion));
        }
        std::ofstream(rejectedPath) << "an older rejected registry";

        const std::vector<char> originalBytes = ReadAllBytes(oar);

        ASSERT_TRUE(Project::Load(root / "Test.oloproj"));
        const ProjectScope projectScope;
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(/*startFileWatcher=*/false);
        }
        Project::Unload();

        ASSERT_TRUE(std::filesystem::exists(rejectedPath));
        EXPECT_EQ(ReadAllBytes(rejectedPath), originalBytes)
            << "the rejected registry must be preserved byte for byte, replacing the older .rejected";

        AssetRegistry rebuilt;
        EXPECT_TRUE(rebuilt.Deserialize(oar)) << "the rebuilt registry is written in the current version";
        EXPECT_FALSE(rebuilt.Exists(AssetHandle{ 424242ULL }));
    }

    // -------------------------------------------------------------------------
    // When the rejected registry cannot be moved aside, Initialize blocks every
    // registry write for the session so the only copy of the scenes' handles is
    // not overwritten. That includes the save in Shutdown, which used to call
    // AssetRegistry::Serialize directly and wrote over it on the way out.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryInvariants, ARejectedRegistryThatCannotBeMovedAsideSurvivesShutdown)
    {
        const std::filesystem::path root = TempDir("blocked-oar");
        std::error_code ec;
        std::filesystem::create_directories(root / "Assets", ec);
        // A non-empty DIRECTORY where the .rejected file would go: neither removing it nor
        // renaming the registry onto it can succeed, on any platform.
        std::filesystem::create_directories(root / "AssetRegistry.oar.rejected" / "occupied", ec);
        ASSERT_FALSE(ec) << ec.message();
        {
            std::ofstream project(root / "Test.oloproj");
            project << "Project:\n"
                       "  Name: BlockedOar\n"
                       "  StartScene: \"\"\n"
                       "  AssetDirectory: \"Assets\"\n"
                       "  ScriptModulePath: \"\"\n";
        }
        const std::filesystem::path oar = root / "AssetRegistry.oar";
        {
            AssetRegistry written;
            written.AddAsset(MakeMetadata(AssetHandle{ 515151ULL }, AssetType::Texture2D, "Assets/Textures/Foo.png"));
            ASSERT_TRUE(written.Serialize(oar));
            std::fstream file(oar, std::ios::binary | std::ios::in | std::ios::out);
            ASSERT_TRUE(file.is_open());
            const u32 otherVersion = AssetRegistry::FileVersion + 1;
            file.write(reinterpret_cast<const char*>(&otherVersion), sizeof(otherVersion));
        }
        const std::vector<char> originalBytes = ReadAllBytes(oar);

        ASSERT_TRUE(Project::Load(root / "Test.oloproj"));
        const ProjectScope projectScope;
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(/*startFileWatcher=*/false);
            EXPECT_FALSE(manager->SerializeAssetRegistry()) << "a save was allowed over the rejected registry";
            EXPECT_EQ(ReadAllBytes(oar), originalBytes);
            manager->Shutdown();
        }
        EXPECT_EQ(ReadAllBytes(oar), originalBytes) << "the shutdown save overwrote the registry it was told to keep";
    }

    // -------------------------------------------------------------------------
    // Cache artefacts (#1664). A cooked embedded texture under Assets/cache/ is
    // git-ignored, so its entry must never reach the tracked AssetRegistry.oar:
    // committed, it names a file a fresh clone does not have (PR #1708 went red
    // on Linux CI with twelve of them). Its handle is derived from its path, so
    // nothing needs to persist it.
    // -------------------------------------------------------------------------
    TEST(AssetRegistryCacheArtefacts, ADirectoryNamedCacheAtAnyDepthMakesACacheArtefact)
    {
        EXPECT_TRUE(AssetRegistry::IsCacheArtefact("Assets/cache/embedded/emb_0123456789abcdef_basecolor.png"));
        EXPECT_TRUE(AssetRegistry::IsCacheArtefact("Assets/Models/cache/x.png"));
        EXPECT_TRUE(AssetRegistry::IsCacheArtefact("Assets/Models/Cache/x.png")) << "git ignores it too (core.ignorecase)";
        EXPECT_TRUE(AssetRegistry::IsCacheArtefact("Assets/CACHE/x.png"));
        EXPECT_TRUE(AssetRegistry::IsCacheArtefact("C:/repo/OloEditor/assets/cache/ibl/x.hdr"));
        EXPECT_FALSE(AssetRegistry::IsCacheArtefact("Assets/Textures/cache.png")) << "a file name is not a directory";
        EXPECT_FALSE(AssetRegistry::IsCacheArtefact("Assets/Textures/cache")) << "git's `**/cache/**` needs a directory";
        EXPECT_FALSE(AssetRegistry::IsCacheArtefact("Assets/cached/x.png"));
        EXPECT_FALSE(AssetRegistry::IsCacheArtefact("Assets/Textures/Foo.png"));

        EXPECT_TRUE(AssetRegistry::IsInFlightCookFile("Assets/cache/embedded/emb_0123456789abcdef_basecolor.tmp00000000deadbeef.png"));
        EXPECT_FALSE(AssetRegistry::IsInFlightCookFile("Assets/cache/embedded/emb_0123456789abcdef_basecolor.png"));
        EXPECT_FALSE(AssetRegistry::IsInFlightCookFile("Assets/Textures/foo.tmp1.png")) << "only a cook writes these";
    }

    TEST(AssetRegistryCacheArtefacts, TheRegistryFileNeverCarriesACacheArtefact)
    {
        const std::filesystem::path cachePath{ "Assets/cache/embedded/emb_0123456789abcdef_basecolor.png" };
        const AssetHandle cacheHandle = AssetRegistry::CacheArtefactHandle(cachePath);
        const AssetMetadata authored = MakeMetadata(AssetHandle{ 777ULL }, AssetType::Texture2D, "Assets/Textures/Foo.png");

        const std::filesystem::path withCache = TempDir("cache-oar") / "WithCache.oar";
        const std::filesystem::path authoredOnly = TempDir("cache-oar") / "AuthoredOnly.oar";
        {
            AssetRegistry registry;
            ASSERT_TRUE(registry.AddAsset(authored));
            ASSERT_TRUE(registry.AddAsset(AssetMetadata{ cacheHandle, AssetType::Texture2D, cachePath }));
            EXPECT_EQ(registry.GetAssetCount(), 2u) << "the cache artefact must still resolve in this session";
            EXPECT_EQ(static_cast<u64>(registry.GetHandleFromPath(cachePath)), static_cast<u64>(cacheHandle));
            ASSERT_TRUE(registry.Serialize(withCache));
        }
        {
            AssetRegistry registry;
            ASSERT_TRUE(registry.AddAsset(authored));
            ASSERT_TRUE(registry.Serialize(authoredOnly));
        }

        const std::vector<char> bytes = ReadAllBytes(withCache);
        const std::string_view text(bytes.data(), bytes.size());
        EXPECT_EQ(text.find("cache/"), std::string_view::npos) << "a cache artefact reached the registry file";
        EXPECT_EQ(bytes, ReadAllBytes(authoredOnly)) << "the cache entry changed the file's bytes";

        AssetRegistry reread;
        ASSERT_TRUE(reread.Deserialize(withCache));
        EXPECT_EQ(reread.GetAssetCount(), 1u);
        EXPECT_FALSE(reread.Exists(cachePath));
    }

    TEST(AssetRegistryCacheArtefacts, AnyHandleButTheDerivedOneIsRefusedAndNoneMovesTheCounter)
    {
        const std::filesystem::path cachePath{ "Assets/cache/embedded/emb_00000000000000ff_linear.png" };
        const AssetHandle derived = AssetRegistry::CacheArtefactHandle(cachePath);
        EXPECT_NE(static_cast<u64>(derived), 0u);
        EXPECT_EQ(static_cast<u64>(AssetRegistry::CacheArtefactHandle(cachePath)), static_cast<u64>(derived))
            << "the handle is not a function of the path";
        EXPECT_NE(static_cast<u64>(AssetRegistry::CacheArtefactHandle("Assets/cache/embedded/other.png")),
                  static_cast<u64>(derived));

        AssetRegistry registry;
        EXPECT_FALSE(registry.AddAsset(AssetMetadata{ AssetHandle{ 42ULL }, AssetType::Texture2D, cachePath }))
            << "a cache artefact under a handle no later session can re-derive was accepted";
        EXPECT_FALSE(registry.Exists(cachePath));

        const AssetHandle before = registry.GenerateHandle();
        ASSERT_TRUE(registry.AddAsset(AssetMetadata{ derived, AssetType::Texture2D, cachePath }));
        const AssetHandle after = registry.GenerateHandle();
        EXPECT_EQ(static_cast<u64>(after), static_cast<u64>(before) + 1u)
            << "the cache artefact's hash handle moved the counter: the next authored asset's handle would depend "
               "on which cache files this machine has";

        // Moving an authored entry onto a cache path keeps its handle, so it is refused too.
        const AssetHandle authored{ 900ULL };
        ASSERT_TRUE(registry.AddAsset(MakeMetadata(authored, AssetType::Texture2D, "Assets/Textures/Bar.png")));
        registry.UpdateMetadata(authored, AssetMetadata{ authored, AssetType::Texture2D, "Assets/cache/embedded/bar.png" });
        EXPECT_EQ(registry.GetMetadata(authored).FilePath, std::filesystem::path{ "Assets/Textures/Bar.png" });

        // A cooked file moved out of cache/ keeps its derived handle under its new, authored
        // path. When the cook writes the file again at the old path, it derives that same handle:
        // the cache entry is refused rather than overwriting the authored one.
        const std::filesystem::path movedFrom{ "Assets/cache/embedded/emb_00000000000000bb_linear.png" };
        const AssetHandle promoted = AssetRegistry::CacheArtefactHandle(movedFrom);
        ASSERT_TRUE(registry.AddAsset(MakeMetadata(promoted, AssetType::Texture2D, "Assets/Textures/Promoted.png")));
        EXPECT_FALSE(registry.AddAsset(AssetMetadata{ promoted, AssetType::Texture2D, movedFrom }))
            << "a regenerated cache artefact replaced the authored entry that holds its handle";
        EXPECT_EQ(registry.GetMetadata(promoted).FilePath, std::filesystem::path{ "Assets/Textures/Promoted.png" });
        EXPECT_FALSE(registry.Exists(movedFrom));
    }

    // A registry written before #1664 can still hold cache entries under random handles.
    TEST(AssetRegistryCacheArtefacts, DeserializeDropsACacheEntryFromAnOlderFile)
    {
        const std::filesystem::path oar = TempDir("cache-oar-old") / "AssetRegistry.oar";
        {
            std::ofstream file(oar, std::ios::binary);
            const auto put = [&file](const auto& value)
            { file.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
            const auto entry = [&](u64 handle, const std::string& path)
            {
                put(handle);
                put(static_cast<u32>(std::to_underlying(AssetType::Texture2D)));
                put(static_cast<u32>(path.size()));
                file.write(path.data(), static_cast<std::streamsize>(path.size()));
            };
            put(AssetRegistry::FileVersion);
            put(u32{ 2 });
            entry(5ULL, "Assets/Textures/Foo.png");
            entry(6ULL, "Assets/cache/embedded/emb_0123456789abcdef_basecolor.png");
        }

        AssetRegistry registry;
        ASSERT_TRUE(registry.Deserialize(oar));
        EXPECT_EQ(registry.GetAssetCount(), 1u);
        EXPECT_TRUE(registry.Exists(AssetHandle{ 5ULL }));
        EXPECT_FALSE(registry.Exists(AssetHandle{ 6ULL })) << "a cache entry from the file was kept";
        // Something (a scene, a stale .omesh) may still hold handle 6: it must not be reissued.
        EXPECT_GT(static_cast<u64>(registry.GenerateHandle()), 6u)
            << "the dropped entry's handle went back into circulation";
    }

    // The editor end to end: the scan and ImportAsset register a cache artefact
    // under its derived handle, the saved registry does not change, a second
    // session finds the same handle, and the pack cook's reader gets it back.
    TEST(AssetRegistryCacheArtefacts, AnEditorSessionLeavesTheRegistryFileAsItFoundIt)
    {
        const std::filesystem::path root = TempDir("cache-oar-editor");
        std::error_code ec;
        std::filesystem::create_directories(root / "Assets" / "Textures", ec);
        std::filesystem::create_directories(root / "Assets" / "cache" / "embedded", ec);
        ASSERT_FALSE(ec) << ec.message();
        {
            std::ofstream project(root / "Test.oloproj");
            project << "Project:\n"
                       "  Name: CacheOar\n"
                       "  StartScene: \"\"\n"
                       "  AssetDirectory: \"Assets\"\n"
                       "  ScriptModulePath: \"\"\n";
        }
        // Neither the scan nor ImportAsset reads the pixels, only the name.
        std::ofstream(root / "Assets" / "Textures" / "Authored.png") << "png";
        const std::filesystem::path cooked = root / "Assets" / "cache" / "embedded" / "emb_0123456789abcdef_basecolor.png";
        const std::filesystem::path late = root / "Assets" / "cache" / "embedded" / "emb_fedcba9876543210_linear.png";
        std::ofstream(cooked) << "png";

        const std::filesystem::path cookedKey{ "Assets/cache/embedded/emb_0123456789abcdef_basecolor.png" };
        const std::filesystem::path lateKey{ "Assets/cache/embedded/emb_fedcba9876543210_linear.png" };

        ASSERT_TRUE(Project::Load(root / "Test.oloproj"));
        const ProjectScope projectScope;
        const std::filesystem::path oar = Project::GetAssetRegistryPath();
        // A registry from before #1664: the authored texture under handle 5, and a cooked one
        // under handle 6, which every session drops.
        constexpr u64 droppedHandle = 6ULL;
        {
            std::ofstream file(oar, std::ios::binary);
            const auto put = [&file](const auto& value)
            { file.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
            const auto entry = [&](u64 handle, const std::string& path)
            {
                put(handle);
                put(static_cast<u32>(std::to_underlying(AssetType::Texture2D)));
                put(static_cast<u32>(path.size()));
                file.write(path.data(), static_cast<std::streamsize>(path.size()));
            };
            put(AssetRegistry::FileVersion);
            put(u32{ 2 });
            entry(5ULL, "Assets/Textures/Authored.png");
            entry(droppedHandle, "Assets/cache/embedded/emb_00000000000000aa_basecolor.png");
        }
        std::vector<char> savedBytes;
        {
            auto manager = Ref<EditorAssetManager>::Create();
            manager->Initialize(/*startFileWatcher=*/false);
            EXPECT_EQ(static_cast<u64>(manager->GetAssetHandleFromFilePath(cookedKey)),
                      static_cast<u64>(AssetRegistry::CacheArtefactHandle(cookedKey)))
                << "the scan registered the cache artefact under a handle that is not derived from its path";
            savedBytes = ReadAllBytes(oar);

            // What Model's cook does when it writes a texture mid-session.
            std::ofstream(late) << "png";
            EXPECT_EQ(static_cast<u64>(manager->ImportAsset(late)),
                      static_cast<u64>(AssetRegistry::CacheArtefactHandle(lateKey)));
            EXPECT_TRUE(manager->SerializeAssetRegistry());
            EXPECT_EQ(ReadAllBytes(oar), savedBytes) << "a cooked texture dirtied the registry file";
        }
        EXPECT_EQ(ReadAllBytes(oar), savedBytes) << "the shutdown save dirtied the registry file";

        // A cook in flight beside the pack build: never registered, never packed.
        std::ofstream(root / "Assets" / "cache" / "embedded" / "emb_0123456789abcdef_basecolor.tmp00000000deadbeef.png") << "half";

        AssetRegistry onDisk;
        ASSERT_TRUE(onDisk.Deserialize(oar));
        EXPECT_EQ(onDisk.GetAssetCount(), 1u) << "only the authored texture belongs in the file";
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(onDisk, Project::GetAssetDirectory(),
                                                             Project::GetProjectDirectory()),
                  std::optional<sizet>{ 2u });
        EXPECT_EQ(static_cast<u64>(onDisk.GetHandleFromPath(lateKey)),
                  static_cast<u64>(AssetRegistry::CacheArtefactHandle(lateKey)))
            << "the pack cook's reader gave the artefact another handle than the session that cooked it";

        {
            auto second = Ref<EditorAssetManager>::Create();
            second->Initialize(/*startFileWatcher=*/false);
            EXPECT_EQ(static_cast<u64>(second->GetAssetHandleFromFilePath(lateKey)),
                      static_cast<u64>(AssetRegistry::CacheArtefactHandle(lateKey)))
                << "a second session did not arrive at the same handle";
        }
        EXPECT_EQ(ReadAllBytes(oar), savedBytes);

        // The file no longer names handle 6, so a reopened registry knows nothing of it.
        // Something (a stale .omesh) may still hold it: a new authored asset must not get it.
        std::ofstream(root / "Assets" / "Textures" / "New.png") << "png";
        {
            auto third = Ref<EditorAssetManager>::Create();
            third->Initialize(/*startFileWatcher=*/false);
            const AssetHandle fresh = third->GetAssetHandleFromFilePath("Assets/Textures/New.png");
            EXPECT_NE(static_cast<u64>(fresh), 0u) << "the scan did not import the new texture";
            EXPECT_NE(static_cast<u64>(fresh), droppedHandle)
                << "a handle dropped with an older file's cache entry went back into circulation";
            EXPECT_EQ(static_cast<u64>(third->GetAssetHandleFromFilePath("Assets/Textures/Authored.png")), 5ULL);
        }
    }

    // The pack cook trusts the count: a walk that could not finish must say so, or the pack
    // ships without the cooked textures past the failure. A self-referencing link makes a real
    // status error (ELOOP, or ERROR_CANT_RESOLVE_FILENAME for a Windows junction).
    TEST(AssetRegistryCacheArtefacts, ACacheWalkThatCannotFinishFailsAndAnEmptyOneIsZero)
    {
        namespace fs = std::filesystem;
        const fs::path root = TempDir("cache-walk");
        const fs::path assets = root / "Assets";
        fs::create_directories(assets / "Textures");
        std::ofstream(assets / "Textures" / "Authored.png") << "png";

        AssetRegistry registry;
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(registry, assets, root), std::optional<sizet>{ 0u })
            << "a complete walk with no cache directory is an empty success";
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(registry, root / "NoAssets", root),
                  std::optional<sizet>{ 0u })
            << "a project without an asset directory holds no cache artefact";

        const fs::path cache = assets / "cache" / "embedded";
        fs::create_directories(cache);
        std::ofstream(cache / "emb_00000000000000aa_basecolor.png") << "png";
        if (!MakeDirectoryLink(cache / "Vanished", cache / "Dangling.png"))
            GTEST_SKIP() << "this host can create neither a symbolic link nor a junction";
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(registry, assets, root), std::optional<sizet>{ 1u })
            << "a file gone before its status was read (what a cook's rename leaves) is skipped, not a failure";

        const fs::path loopEntry = cache / "Loop.png";
        ASSERT_TRUE(MakeDirectoryLink(loopEntry, loopEntry));
        std::error_code statusEc;
        static_cast<void>(fs::status(loopEntry, statusEc));
        ASSERT_TRUE(statusEc && statusEc != std::errc::no_such_file_or_directory)
            << "the self-link did not produce a status error here: " << statusEc.message();
        AssetRegistry entryFails;
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(entryFails, assets, root), std::nullopt)
            << "an entry whose status could not be read was skipped, and the walk reported success";

        const fs::path loopDirectory = root / "LoopAssets";
        ASSERT_TRUE(MakeDirectoryLink(loopDirectory, loopDirectory));
        AssetRegistry directoryFails;
        EXPECT_EQ(EditorAssetManager::RegisterCacheArtefacts(directoryFails, loopDirectory, root), std::nullopt)
            << "an asset directory whose status could not be read was reported as an empty walk";
    }

} // namespace OloEngine::Tests
