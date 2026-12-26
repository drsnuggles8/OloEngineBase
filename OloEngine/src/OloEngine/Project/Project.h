#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Asset/AssetManager/AssetManagerBase.h"
#include "OloEngine/Renderer/QualityTiering.h"

#include <string>
#include <filesystem>

namespace OloEngine
{
    struct ProjectConfig
    {
        std::string Name = "Untitled";

        std::filesystem::path StartScene;

        std::filesystem::path AssetDirectory;
        std::filesystem::path ScriptModulePath;

        // The native game module this project needs (`GameModule:` in the
        // .oloproj, issue #1731); empty for a project without one. A binary that
        // was not linked with this module refuses to open the project:
        // Project::Load returns null and GetLastLoadError() names the module.
        std::string GameModule;

        // Auto-save
        bool EnableAutoSave = true;
        int AutoSaveIntervalSeconds = 300; // 5 minutes

        // Quality tiering
        QualityTieringSettings QualityTiering;
    };

    class Project : public RefCounted
    {
      public:
        static const std::filesystem::path& GetProjectDirectory()
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return s_ActiveProject->m_ProjectDirectory;
        }

        // The .oloproj the active project was loaded from or last saved to; empty
        // for one made in memory. Its folder may hold another.
        static const std::filesystem::path& GetProjectFile()
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return s_ActiveProject->m_ProjectFile;
        }

        static std::filesystem::path GetAssetDirectory()
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return GetProjectDirectory() / s_ActiveProject->m_Config.AssetDirectory;
        }

        static std::filesystem::path GetAssetFileSystemPath(const std::filesystem::path& path)
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return GetAssetDirectory() / path;
        }

        static std::filesystem::path GetAssetRelativeFileSystemPath(const std::filesystem::path& path)
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return std::filesystem::relative(path, GetAssetDirectory());
        }

        static std::filesystem::path GetAssetRegistryPath()
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return GetProjectDirectory() / "AssetRegistry.oar";
        }

        static std::filesystem::path GetInputActionMapPath()
        {
            OLO_CORE_ASSERT(s_ActiveProject);
            return GetProjectDirectory() / "Config" / "InputActions.yaml";
        }

        const std::filesystem::path& GetDirectory() const
        {
            return m_ProjectDirectory;
        }

        std::filesystem::path GetAssetDir() const
        {
            return m_ProjectDirectory / m_Config.AssetDirectory;
        }

        ProjectConfig& GetConfig()
        {
            return m_Config;
        }

        const ProjectConfig& GetConfig() const
        {
            return m_Config;
        }

        static Ref<Project> GetActive()
        {
            return s_ActiveProject;
        }

        // @brief Get the current project's asset manager
        // @return Reference to the active asset manager
        static Ref<AssetManagerBase> GetAssetManager()
        {
            OLO_CORE_ASSERT(s_AssetManager);
            return s_AssetManager;
        }

        // @brief Whether an asset manager has been set (GetAssetManager asserts;
        // headless callers that must degrade gracefully check this first)
        static bool HasAssetManager()
        {
            return static_cast<bool>(s_AssetManager);
        }

        // @brief Set the active asset manager for the project
        // @param assetManager Asset manager to set as active
        static void SetAssetManager(const Ref<AssetManagerBase>& assetManager)
        {
            OLO_CORE_ASSERT(assetManager);
            s_AssetManager = assetManager;
        }

        static Ref<Project> New();
        // Interactive switches can drain the previous manager after parsing
        // succeeds, while its project is still active.
        static Ref<Project> Load(const std::filesystem::path& path, bool shutdownPreviousAssets = false);
        static bool SaveActive(const std::filesystem::path& path);

        // @brief Drop the active project AND its asset manager. Called by
        // ~Application after the layers detach: these two statics otherwise
        // keep every loaded asset — and its GPU buffers — alive until static
        // destruction, which is AFTER the window destroys the graphics
        // context (on Vulkan that is a VMA "allocations not freed" abort at
        // vmaDestroyAllocator, #691).
        static void Unload();

        // @brief Put back a pair taken from GetActive() and GetAssetManager(),
        // either of them null: the same objects, not rebuilt copies, so a holder
        // of the captured Ref still sees the active one. For code that must leave
        // the process-wide project as it found it (the test harness's
        // ProjectIsolation listener). Releases the current asset manager before
        // the project, as Unload does.
        static void RestoreActive(const Ref<Project>& project, const Ref<AssetManagerBase>& assetManager);

        // Why the most recent Load() or NewInMemory() returned null, as one
        // sentence fit for a dialog; empty after a success. Set for the refusals a
        // user can act on (today: a project whose native game module this binary
        // was not built with). A malformed file is reported in the log by the
        // serializer and leaves this at a generic message.
        static const std::string& GetLastLoadError()
        {
            return s_LastLoadError;
        }

        /// Make an in-memory project rooted at `directory` the active one, with
        /// no `.oloproj` on disk.
        ///
        /// This is what a SHIPPED GAME uses. A built game has no project file —
        /// the build pipeline flattens it into `game.manifest` plus an asset
        /// pack — but the engine still resolves asset-relative paths through the
        /// statics above (`LuaScriptComponent::ScriptFile`,
        /// `AnimationStateComponent::m_SourceFilePath`, the audio-events YAML),
        /// and every one of them asserts without an active project. Without
        /// this, a shipped game crashes the moment it loads a scene carrying a
        /// Lua script.
        ///
        /// Returns null, leaving the active project untouched, when `config` names
        /// a native game module this binary was not linked with
        /// (GetLastLoadError() says which).
        static Ref<Project> NewInMemory(const std::filesystem::path& directory, const ProjectConfig& config);

      private:
        ProjectConfig m_Config;
        std::filesystem::path m_ProjectDirectory;
        std::filesystem::path m_ProjectFile;

        inline static Ref<Project> s_ActiveProject;
        inline static Ref<AssetManagerBase> s_AssetManager;
        inline static std::string s_LastLoadError;
    };
} // namespace OloEngine
