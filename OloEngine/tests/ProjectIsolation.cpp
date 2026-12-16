#include "OloEnginePCH.h"
#include "ProjectIsolation.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/AssetManagerBase.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Project/Project.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine::Tests::ProjectIsolation
{
    namespace
    {
        struct Snapshot
        {
            Ref<Project> ActiveProject;
            Ref<AssetManagerBase> AssetManager;
            std::unordered_set<AssetHandle> MemoryAssets;
        };

        [[nodiscard]] Snapshot Capture()
        {
            return { Project::GetActive(), Project::HasAssetManager() ? Project::GetAssetManager() : nullptr,
                     SnapshotMemoryAssets() };
        }

        [[nodiscard]] bool ProjectAndManagerUnchanged(const Snapshot& before)
        {
            const Ref<Project> active = Project::GetActive();
            const Ref<AssetManagerBase> manager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            return active.Raw() == before.ActiveProject.Raw() && manager.Raw() == before.AssetManager.Raw();
        }

        // Back to exactly `before`: the captured objects themselves, so a suite
        // that holds the project it set up in SetUpTestSuite still sees that one
        // when a test swapped only the asset manager.
        //
        // The test's asset manager must die while the test's project is still
        // active: EditorAssetManager::Shutdown writes its registry to whichever
        // project is active then. So nothing here may hold it past the swap, or
        // its registry overwrites the restored project's AssetRegistry.oar.
        // RestoreActive swaps the asset manager before the project.
        void Restore(const Snapshot& before, const std::string& owner)
        {
            {
                const Ref<Project> leftProject = Project::GetActive();
                const Ref<AssetManagerBase> leftManager =
                    Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
                OLO_CORE_INFO("[test isolation] {} left project '{}' active{}; restoring the {} it found", owner,
                              leftProject ? leftProject->GetDirectory().string() : std::string("(none)"),
                              leftManager ? " with its asset manager" : "",
                              before.ActiveProject ? "project" : "empty state");
            }
            // Drops the test's asset manager, and with it every asset only it held.
            Project::RestoreActive(before.ActiveProject, before.AssetManager);
        }

        class ProjectIsolationListener final : public ::testing::EmptyTestEventListener
        {
            void OnTestSuiteStart(const ::testing::TestSuite& /*suite*/) override
            {
                m_Suite = Capture();
            }
            void OnTestSuiteEnd(const ::testing::TestSuite& suite) override
            {
                const std::string owner = std::string("suite ") + suite.name();
                if (!ProjectAndManagerUnchanged(m_Suite))
                {
                    Restore(m_Suite, owner);
                }
                if (m_Suite.AssetManager && Project::HasAssetManager() &&
                    Project::GetAssetManager().Raw() == m_Suite.AssetManager.Raw())
                {
                    (void)CheckAndRestoreMemoryAssets(m_Suite.MemoryAssets, owner, __FILE__, __LINE__);
                }
                m_Suite = {};
            }
            void OnTestStart(const ::testing::TestInfo& /*info*/) override
            {
                m_Test = Capture();
            }
            void OnTestEnd(const ::testing::TestInfo& info) override
            {
                const std::string owner = std::string(info.test_suite_name()) + "." + info.name();
                if (!ProjectAndManagerUnchanged(m_Test))
                {
                    Restore(m_Test, owner);
                }
                if (m_Test.AssetManager && Project::HasAssetManager() &&
                    Project::GetAssetManager().Raw() == m_Test.AssetManager.Raw())
                {
                    const char* const file = info.file() != nullptr ? info.file() : __FILE__;
                    const int line = info.file() != nullptr ? info.line() : __LINE__;
                    (void)CheckAndRestoreMemoryAssets(m_Test.MemoryAssets, owner, file, line);
                }
                m_Test = {};
            }

            Snapshot m_Suite;
            Snapshot m_Test;
        };
    } // namespace

    std::unordered_set<AssetHandle> SnapshotMemoryAssets()
    {
        std::unordered_set<AssetHandle> handles;
        if (!Project::HasAssetManager())
        {
            return handles;
        }
        const Ref<AssetManagerBase> manager = Project::GetAssetManager();
        for (u16 type = 1; type <= std::to_underlying(AssetType::ContentDefinitions); ++type)
        {
            for (const AssetHandle handle : manager->GetAllAssetsWithType(static_cast<AssetType>(type)))
            {
                if (AssetManager::IsMemoryAsset(handle))
                {
                    handles.insert(handle);
                }
            }
        }
        return handles;
    }

    u32 RemoveAddedMemoryAssets(const std::unordered_set<AssetHandle>& baseline)
    {
        if (!Project::HasAssetManager())
        {
            return 0u;
        }
        u32 removed = 0u;
        for (const AssetHandle handle : SnapshotMemoryAssets())
        {
            if (!baseline.contains(handle))
            {
                AssetManager::RemoveAsset(handle);
                ++removed;
            }
        }
        return removed;
    }

    u32 DescribeMemoryAssetLeak(const std::unordered_set<AssetHandle>& baseline,
                                const std::unordered_set<AssetHandle>& now, std::string& outDetail)
    {
        std::vector<u64> leaked;
        for (const AssetHandle handle : now)
        {
            if (!baseline.contains(handle))
            {
                leaked.push_back(static_cast<u64>(handle));
            }
        }
        if (leaked.empty())
        {
            return 0u;
        }
        std::sort(leaked.begin(), leaked.end());
        if (!outDetail.empty())
        {
            outDetail += "; ";
        }
        outDetail += std::to_string(leaked.size()) + " leaked memory-only asset(s): [";
        for (sizet i = 0; i < leaked.size(); ++i)
        {
            if (i > 0)
            {
                outDetail += ", ";
            }
            outDetail += std::to_string(leaked[i]);
        }
        outDetail += "]";
        return static_cast<u32>(leaked.size());
    }

    u32 CheckAndRestoreMemoryAssets(const std::unordered_set<AssetHandle>& baseline, const std::string& owner,
                                    const char* file, const int line)
    {
        const std::unordered_set<AssetHandle> now = SnapshotMemoryAssets();
        std::string detail;
        const u32 leakedCount = DescribeMemoryAssetLeak(baseline, now, detail);
        if (leakedCount == 0u)
        {
            return 0u;
        }
        (void)RemoveAddedMemoryAssets(baseline);
        ADD_FAILURE_AT(file, line)
            << "Memory-only asset leak in active AssetManager: " << detail << ". " << owner
            << " registered memory-only asset(s) without removing them on exit "
               "(use ProjectIsolation::ScopedMemoryAssetGuard, docs/agent-rules/fixture-assets-outlive-the-case.md). "
               "The listener removed them so later tests are unaffected.";
        return leakedCount;
    }

    ScopedProjectRestore::ScopedProjectRestore()
        : m_PreviousProject(Project::GetActive()),
          m_PreviousAssetManager(Project::HasAssetManager() ? Project::GetAssetManager() : nullptr)
    {
    }

    ScopedProjectRestore::~ScopedProjectRestore()
    {
        Project::RestoreActive(m_PreviousProject, m_PreviousAssetManager);
    }

    bool ScopedProjectRestore::MountTempProject(const std::filesystem::path& projectDir, std::string_view name)
    {
        std::error_code ec;
        std::filesystem::create_directories(projectDir / "Assets", ec);
        if (ec)
        {
            return false;
        }
        const std::filesystem::path projectFile = projectDir / (std::string(name) + ".oloproj");
        {
            std::ofstream proj(projectFile);
            if (!proj)
            {
                return false;
            }
            proj << "Project:\n"
                 << "  Name: " << name << "\n"
                 << "  StartScene: \"\"\n"
                 << "  AssetDirectory: \"Assets\"\n"
                 << "  ScriptModulePath: \"\"\n";
            if (!proj.good())
            {
                return false;
            }
        }
        if (!Project::Load(projectFile))
        {
            return false;
        }
        auto assetManager = Ref<EditorAssetManager>::Create();
        assetManager->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(assetManager);
        return true;
    }

    ScopedMemoryAssetGuard::ScopedMemoryAssetGuard()
        : m_AssetManager(Project::HasAssetManager() ? Project::GetAssetManager().Raw() : nullptr),
          m_Baseline(SnapshotMemoryAssets())
    {
    }

    ScopedMemoryAssetGuard::~ScopedMemoryAssetGuard()
    {
        if (m_AssetManager != nullptr && Project::HasAssetManager() &&
            Project::GetAssetManager().Raw() == m_AssetManager)
        {
            (void)RemoveAddedMemoryAssets(m_Baseline);
        }
    }

    void RegisterListener()
    {
        ::testing::UnitTest::GetInstance()->listeners().Append(new ProjectIsolationListener());
    }
} // namespace OloEngine::Tests::ProjectIsolation
