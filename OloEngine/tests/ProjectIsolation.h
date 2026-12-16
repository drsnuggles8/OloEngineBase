#pragma once

// Every test and every suite leaves the active Project, its asset manager, and
// any memory-only assets in a reused asset manager as it found them.
//
// Project::s_ActiveProject and Project::s_AssetManager are process-wide, and the
// asset manager owns every asset loaded through it. A test that loads a project
// and returns without unloading it keeps those assets resident for every test
// after it, until some later test happens to load another project. In a
// whole-suite process that is gigabytes: FoxCoatEvidenceTest left its fox models,
// coats and textures active (+1.3 GB that stayed), and the AMD nightly crossed its
// 6 GiB ceiling in AcceptanceSceneTest on what the evidence suites before it had
// kept. Forty-odd test files switch the project without restoring it, and a test
// that reuses "whatever project is active" picks up the previous test's assets.
//
// This listener is the one owner of that restore, as CleanSlateListener is for
// temp directories: it snapshots both references and any memory-only assets in
// the active manager when a suite and a test start and puts them back when they
// end, logging which test left a project behind and failing loudly if a test
// leaves memory-only assets behind in a reused asset manager.
// gtest destroys the test object before OnTestEnd, so the fixture's own
// references are gone by then and the restore releases what only the asset
// manager still held.
//
// Tests that swap the active Project / AssetManager or register memory-only
// assets should also use `ScopedProjectRestore` and `ScopedMemoryAssetGuard` so
// cleanup runs deterministically on every exit path (including ASSERT_*
// failures, GTEST_SKIP(), and before TearDown removes temp directories).

#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>

namespace OloEngine
{
    class AssetManagerBase;
    class Project;
} // namespace OloEngine

namespace OloEngine::Tests::ProjectIsolation
{
    // Appends the listener; call after InitGoogleTest and before RUN_ALL_TESTS.
    void RegisterListener();

    // Snapshot of every memory-only AssetHandle currently registered in the
    // active AssetManager (empty if no AssetManager is active).
    [[nodiscard]] std::unordered_set<AssetHandle> SnapshotMemoryAssets();

    // Removes every memory-only asset currently registered in the active
    // AssetManager that was not present in `baseline`. Returns how many were
    // removed.
    u32 RemoveAddedMemoryAssets(const std::unordered_set<AssetHandle>& baseline);

    // Compares `now` against `baseline` for leaked memory-only assets. Appends
    // a human-readable summary to `outDetail` and returns the number of leaks.
    u32 DescribeMemoryAssetLeak(const std::unordered_set<AssetHandle>& baseline,
                                const std::unordered_set<AssetHandle>& now, std::string& outDetail);

    // Checks the currently active AssetManager for memory-only assets not in
    // `baseline`. If any leaked, removes them so later tests are unaffected and
    // records a GoogleTest failure at `file:line`. Returns the number of leaks.
    u32 CheckAndRestoreMemoryAssets(const std::unordered_set<AssetHandle>& baseline, const std::string& owner,
                                    const char* file, int line);

    // RAII guard: captures the active Project and AssetManager on construction
    // and restores them via Project::RestoreActive on destruction on every exit
    // path (normal return, ASSERT_* failure, GTEST_SKIP(), exception).
    //
    // Declare ScopedProjectRestore BEFORE any local Ref<EditorAssetManager> so
    // the local Ref drops first and RestoreActive destroys the temporary asset
    // manager while its own project is still active — or call MountTempProject()
    // which holds no extra Ref.
    class ScopedProjectRestore
    {
      public:
        ScopedProjectRestore();
        ~ScopedProjectRestore();

        ScopedProjectRestore(const ScopedProjectRestore&) = delete;
        ScopedProjectRestore& operator=(const ScopedProjectRestore&) = delete;
        ScopedProjectRestore(ScopedProjectRestore&&) = delete;
        ScopedProjectRestore& operator=(ScopedProjectRestore&&) = delete;

        // Creates `<projectDir>/Assets` and `<projectDir>/<name>.oloproj`,
        // loads it with Project::Load, mounts a fresh EditorAssetManager
        // (file watcher off), and drops the local Ref so Project::s_AssetManager
        // is the sole owner.
        [[nodiscard]] static bool MountTempProject(const std::filesystem::path& projectDir, std::string_view name);

      private:
        Ref<Project> m_PreviousProject;
        Ref<AssetManagerBase> m_PreviousAssetManager;
    };

    // RAII guard: snapshots memory-only assets in the currently active
    // AssetManager on construction and removes any newly added ones on
    // destruction if the same AssetManager is still active.
    class ScopedMemoryAssetGuard
    {
      public:
        ScopedMemoryAssetGuard();
        ~ScopedMemoryAssetGuard();

        ScopedMemoryAssetGuard(const ScopedMemoryAssetGuard&) = delete;
        ScopedMemoryAssetGuard& operator=(const ScopedMemoryAssetGuard&) = delete;
        ScopedMemoryAssetGuard(ScopedMemoryAssetGuard&&) = delete;
        ScopedMemoryAssetGuard& operator=(ScopedMemoryAssetGuard&&) = delete;

      private:
        const AssetManagerBase* m_AssetManager = nullptr;
        std::unordered_set<AssetHandle> m_Baseline;
    };
} // namespace OloEngine::Tests::ProjectIsolation
