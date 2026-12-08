#pragma once

#include "AssetManagerBase.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Asset/AssetFileWatchPolicy.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/AssetImporter.h"
#include "OloEngine/Asset/AssetSystem/EditorAssetSystem.h"
#include "OloEngine/Core/Events/EditorEvents.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Threading/SharedMutex.h"

#include <filesystem>
#include <array>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <type_traits>
#include <utility>

#if OLO_ASYNC_ASSETS
#include <atomic>
#include <memory>
#include <mutex>
#include "OloEngine/Task/Task.h"
#include "FileWatch.hpp"
#endif

namespace OloEngine
{
    class Texture2D;

    /**
     * @brief Editor asset manager with file-based loading and hot-reload support
     *
     * The EditorAssetManager is designed for development builds where assets
     * are loaded from individual files and can be hot-reloaded when modified.
     * It provides:
     *
     * - File-based asset loading with hot-reload
     * - Asset registry management and serialization
     * - File system monitoring and change detection
     * - Asynchronous asset loading thread
     * - Asset metadata caching and validation
     * - Comprehensive dependency tracking and resolution
     *
     * This manager is more complex than RuntimeAssetManager but provides
     * the flexibility needed during development.
     */
    class EditorAssetManager : public AssetManagerBase
    {
      public:
        EditorAssetManager();
        virtual ~EditorAssetManager();

        // AssetManagerBase interface implementation.
        // `startFileWatcher = true` is the editor-runtime default and spawns the
        // background filewatch::FileWatch thread for hot-reload. Test fixtures and
        // headless contexts should pass `false`: the watcher's callback thread
        // enqueues onto the FNamedThreadManager singleton, which races its global
        // destructor at process exit (caught by TSan on Linux CI).
        virtual void Initialize(bool startFileWatcher = true);
        // Mount the saved handles without scanning, watching, or rewriting the project registry.
        void InitializeReadOnly();
        // Make existing cache files visible to serializers through this manager.
        [[nodiscard]] bool RegisterProjectCacheArtefacts();
        void Shutdown() noexcept override;

        AssetType GetAssetType(AssetHandle assetHandle) const noexcept override;
        Ref<Asset> GetAsset(AssetHandle assetHandle) override;
        AsyncAssetResult<Asset> GetAssetAsync(AssetHandle assetHandle) override;

        void AddMemoryOnlyAsset(Ref<Asset> asset) override;
        [[nodiscard]] bool ReloadData(AssetHandle assetHandle) override;
        [[nodiscard]] bool ReloadData(AssetHandle assetHandle, bool& retainedPreviousImage);
        void ReloadDataAsync(AssetHandle assetHandle) override;
        [[nodiscard]] bool EnsureCurrent(AssetHandle assetHandle) override;
        [[nodiscard]] bool EnsureAllLoadedCurrent() override;
        [[nodiscard]] bool IsAssetHandleValid(AssetHandle assetHandle) const noexcept override;
        Ref<Asset> GetMemoryAsset(AssetHandle handle) const override;
        [[nodiscard]] bool IsAssetLoaded(AssetHandle handle) const noexcept override;
        [[nodiscard]] bool IsAssetValid(AssetHandle handle) const noexcept override;
        [[nodiscard]] bool IsAssetMissing(AssetHandle handle) const noexcept override;
        [[nodiscard]] bool IsMemoryAsset(AssetHandle handle) const noexcept override;
        [[nodiscard]] bool IsPhysicalAsset(AssetHandle handle) const noexcept override;
        void RemoveAsset(AssetHandle handle) override;

        // Drops every loaded (file-backed) asset while keeping the registry, the memory-only
        // assets and the dependency graph, so the next GetAsset loads from disk again. For a
        // caller that walks many scenes through one manager and wants each scene's footprint
        // released before the next: the loaded set otherwise grows with every scene until
        // Shutdown (AssetSceneLoadTest measured 5.7 GB committed across the sandbox scenes).
        void UnloadLoadedAssets();

        // Dependency management
        void RegisterDependency(AssetHandle handle, AssetHandle dependency) override;
        void DeregisterDependency(AssetHandle handle, AssetHandle dependency) override;
        void DeregisterDependencies(AssetHandle handle) override;
        std::unordered_set<AssetHandle> GetDependencies(AssetHandle handle) const override;
        std::unordered_map<AssetHandle, std::unordered_set<AssetHandle>> GetAllDependencies() const override;

        void SyncWithAssetThread() noexcept override;

        std::unordered_set<AssetHandle> GetAllAssetsWithType(AssetType type) const override;

        std::unordered_map<AssetHandle, Ref<Asset>> GetLoadedAssets() const override;
        void ForEachLoadedAsset(const std::function<bool(AssetHandle, const Ref<Asset>&)>& callback) const override;

        // Editor-specific methods

        /**
         * @brief Get asset metadata by handle
         * @param handle Asset handle
         * @return Copy of asset metadata (thread-safe - returns by value to prevent dangling reference)
         */
        AssetMetadata GetMetadata(AssetHandle handle) const;

        /**
         * @brief Get asset metadata by handle (base class override)
         * @param handle Asset handle
         * @return Copy of asset metadata (thread-safe)
         */
        AssetMetadata GetAssetMetadata(AssetHandle handle) const noexcept override
        {
            return GetMetadata(handle);
        }

        /**
         * @brief Set asset metadata (thread-safe)
         * @param handle Asset handle
         * @param metadata New metadata to set
         *
         * Registers the asset when @p handle is not in the registry yet, and
         * updates it when it is -- so a caller that minted its own handle can use
         * this to register it. `metadata.Handle` is overwritten with @p handle.
         *
         * @return False when the registry refused it (logged): a path under a `cache/`
         *         directory with a handle other than AssetRegistry::HandleForNewEntry's (#1664).
         */
        [[nodiscard]] bool SetMetadata(AssetHandle handle, const AssetMetadata& metadata);

        /**
         * @brief Update asset status (thread-safe)
         * @param handle Asset handle
         * @param status New status
         */
        void SetAssetStatus(AssetHandle handle, AssetStatus status);

        /**
         * @brief Get asset handle from file path
         * @param filepath File path to look up
         * @return Asset handle or 0 if not found
         */
        AssetHandle GetAssetHandleFromFilePath(const std::filesystem::path& filepath);

        /**
         * @brief Get asset type from file extension
         * @param extension File extension (with or without leading dot)
         * @return Asset type or AssetType::None if not recognized
         */
        AssetType GetAssetTypeFromExtension(const std::string& extension);

        /**
         * @brief Get default file extension for asset type
         * @param type Asset type
         * @return Default extension for the type
         */
        std::string GetDefaultExtensionForAssetType(AssetType type);

        /**
         * @brief Get asset type from file path
         * @param path File path to analyze
         * @return Asset type based on file extension
         */
        AssetType GetAssetTypeFromPath(const std::filesystem::path& path);

        /**
         * @brief The type a file on disk registers as: its extension's type, except
         * that an Alembic archive holding only curves registers as nothing (#1542).
         * Such an archive is a groom SOURCE, which "Import as Groom" cooks into the
         * .ologroom the registry does hold. Registered as a MeshSource, every load
         * of it failed with "no polymesh/subd geometry", and the pack builder loads
         * every entry on every Build Game. Reads the archive's object headers; an
         * archive that cannot be read keeps its extension's type, so loading it
         * still fails by name.
         * @param absolutePath The file on disk
         * @return The type to register, or AssetType::None for "do not register"
         */
        [[nodiscard]] static AssetType GetRegistrationType(const std::filesystem::path& absolutePath);

        /**
         * @brief Get file system path from asset handle
         * @param handle Asset handle
         * @return Absolute file system path
         */
        std::filesystem::path GetFileSystemPath(AssetHandle handle);

        /**
         * @brief Get file system path from asset metadata
         * @param metadata Asset metadata
         * @return Absolute file system path
         */
        std::filesystem::path GetFileSystemPath(const AssetMetadata& metadata) const;

        /**
         * @brief Get file system path as string
         * @param metadata Asset metadata
         * @return Absolute file system path as string
         */
        std::string GetFileSystemPathString(const AssetMetadata& metadata);

        /**
         * @brief Get project-relative path from absolute path
         * @param filepath Absolute file path
         * @return Project-relative path
         */
        std::filesystem::path GetRelativePath(const std::filesystem::path& filepath) const;

        /**
         * @brief The registry key for a file, given a project root.
         *
         * Project-relative when a relative path exists, and the ABSOLUTE path
         * when one does not — which on Windows is any file on a different
         * drive from the project. Never empty for a non-empty input: an empty
         * key is what issue #1098 was, and it is silent, because every consumer
         * spells the read `projectDir / key` and an empty key resolves to the
         * project directory itself rather than to nothing.
         *
         * Static and pure so the drive-crossing case is unit-testable without a
         * second volume — `std::filesystem::relative` decides it lexically.
         */
        [[nodiscard]] static std::filesystem::path MakeRegistryKey(const std::filesystem::path& filepath,
                                                                   const std::filesystem::path& projectPath);

        /**
         * @brief Register every asset file under a `cache` directory of assetDirectory.
         *
         * Cache artefacts are never in a registry file (AssetRegistry::IsCacheArtefact,
         * #1664), so a reader of that file — the asset-pack cook — adds them back from disk
         * with this, each under its derived handle, the one an editor session gave it.
         *
         * @return The number of files registered, or nullopt when the walk could not finish: the
         *         directory iterator or the status of assetDirectory or of an entry reported an
         *         error. The artefacts after that point are missing, and a pack built from the
         *         registry would ship without them, so the caller stops. A complete walk that found
         *         none is 0, and so is a missing assetDirectory; an entry deleted mid-walk is skipped.
         */
        [[nodiscard]] static std::optional<sizet> RegisterCacheArtefacts(AssetRegistry& registry,
                                                                         const std::filesystem::path& assetDirectory,
                                                                         const std::filesystem::path& projectPath);

        /**
         * @brief Check if file exists for given metadata
         * @param metadata Asset metadata to check
         * @return True if file exists on disk
         */
        bool FileExists(AssetMetadata& metadata) const;

        /**
         * @brief Create or replace an asset of specified type
         * @tparam T Asset type to create
         * @tparam Args Constructor arguments
         * @param path File path for the asset
         * @param args Constructor arguments for the asset
         * @return Created/replaced asset
         */
        template<typename T, typename... Args>
        Ref<T> CreateOrReplaceAsset(const std::filesystem::path& path, Args&&... args)
        {
            static_assert(std::is_base_of<Asset, T>::value, "CreateOrReplaceAsset only works for types derived from Asset");

            // Check if asset for this file already exists.
            // If it does, and its the same type we just replace existing asset
            // Otherwise we create a whole new asset.
            auto relativePath = GetRelativePath(path);
            auto handle = GetAssetHandleFromFilePath(relativePath);
            AssetMetadata metadata = handle ? GetMetadata(handle) : AssetMetadata{};
            if (metadata.Type != T::GetStaticType())
            {
                metadata = {};
            }

            const bool replaceAsset = metadata.Handle != 0;
            if (!replaceAsset)
            {
                // A fresh unique handle, or for a cache artefact the one derived from its
                // path, which is the only handle the registry accepts for it (#1664).
                metadata.Handle = AssetRegistry::HandleForNewEntry(relativePath);
                metadata.FilePath = relativePath;
                metadata.Type = T::GetStaticType();
                metadata.IsDataLoaded = true;
            }

            Ref<T> asset = Ref<T>::Create(std::forward<Args>(args)...);
            // SetHandle is protected on Asset, but EditorAssetManager is
            // friended so we can call it through the base class.
            asset->Asset::SetHandle(metadata.Handle);

            // Write the file BEFORE registering anything: an asset whose save
            // failed must not appear in the registry, or replace the loaded copy
            // of the one already on disk. The old file is intact (the write is
            // atomic), so on a replace the registered asset is still correct.
            if (!AssetImporter::Serialize(metadata, asset))
            {
                OLO_CORE_ERROR_TAG("AssetManager", "Could not save {}; the asset was not {}", metadata.FilePath.string(),
                                   replaceAsset ? "replaced" : "created");
                return nullptr;
            }

            m_LoadedAssets[metadata.Handle] = asset;

            // Read serialized timestamp
            auto absolutePath = GetFileSystemPath(metadata);
            std::error_code timeError;
            metadata.LastWriteTime = std::filesystem::last_write_time(absolutePath, timeError);
            if (!SetMetadata(metadata.Handle, metadata))
            {
                m_LoadedAssets.erase(metadata.Handle);
                OLO_CORE_ERROR_TAG("AssetManager", "Saved {}, but the asset registry refused it (see the error above); "
                                                   "it is not registered",
                                   metadata.FilePath.string());
                return nullptr;
            }
            // The asset is registered in memory either way. The next registry write
            // (any import or create) persists it; a restart before that loses the handle.
            if (!replaceAsset && !SerializeAssetRegistry())
                OLO_CORE_ERROR_TAG("AssetManager", "Created {}, but the asset registry could not be written: the new "
                                                   "handle exists only in this session until the next registry write",
                                   metadata.FilePath.string());

            if (replaceAsset)
            {
                OLO_CORE_INFO_TAG("AssetManager", "Replaced asset {}", metadata.FilePath.string());
                UpdateDependents(metadata.Handle);
                IncrementAssetGeneration(metadata.Handle);
                // Dispatch AssetReloadedEvent on main thread so UI layers can handle it safely
                auto reloadHandle = metadata.Handle;
                auto reloadType = metadata.Type;
                auto reloadPath = metadata.FilePath;
                // TryGet, not Get — see the twin dispatch in ReloadData for why a
                // queued task must not assume an Application still exists.
                Tasks::EnqueueGameThreadTask(
                    [reloadHandle, reloadType, reloadPath]() mutable
                    {
                        if (auto* app = Application::TryGet())
                        {
                            AssetReloadedEvent evt(reloadHandle, reloadType, reloadPath);
                            app->OnEvent(evt);
                        }
                    },
                    "AssetReloadedEvent");
            }

            return asset;
        }

        /**
         * @brief Replace a loaded asset (for hot-reload)
         * @param handle Asset handle
         * @param newAsset New asset to replace with
         */
        void ReplaceLoadedAsset(AssetHandle handle, Ref<Asset> newAsset);

        /**
         * @brief Write asset registry to file
         * @return True if successful
         */
        bool WriteRegistryToFile();

        /**
         * @brief Import an asset from a file path
         * @param filepath Path to the asset file
         * @return Handle of the imported asset, or 0 if failed
         */
        AssetHandle ImportAsset(const std::filesystem::path& filepath);
        [[nodiscard]] Ref<Texture2D> ImportTexture(const std::filesystem::path& filepath, bool srgb);
        Ref<Asset> GetSceneTexture(AssetHandle assetHandle, bool srgb) override;

        /**
         * @brief Serialize the asset registry to disk
         *
         * Takes no EditorAssetManager-level lock — AssetRegistry::Serialize does its
         * own shared locking, which is all a single self-synchronised call needs. It
         * is therefore safe to call from anywhere, including from a caller that
         * already holds m_RegistryMutex. That is deliberate: m_RegistryMutex is a
         * non-recursive FSharedMutex, so while this function did lock, a caller that
         * reached it holding the lock parked forever with no assert and no log line
         * (issues #439 and #863, same line, two different triggers).
         *
         * @return True if serialization was successful
         */
        bool SerializeAssetRegistry();

        /**
         * @brief Deserialize the asset registry from disk
         * @return True if deserialization was successful
         */
        bool DeserializeAssetRegistry();

        /**
         * @brief Process file system events (for hot-reload)
         * @param event File system event to process
         */
        void ProcessFileSystemEvent(const FileSystemEvent& event);

        /**
         * @brief Regenerate asset registry by scanning the project directory
         */
        void RegenerateAssetRegistry();

        /**
         * @brief Notify the assets that DEPEND ON `handle` that it was updated.
         *
         * Walks m_AssetDependents, i.e. the reverse edges registered by
         * RegisterDependency(dependent, dependency), and calls
         * Asset::OnDependencyUpdated on each — a material whose texture was
         * reloaded, a static mesh whose mesh source changed.
         *
         * There used to be an UpdateDependencies(handle) beside this that walked
         * the FORWARD edges and notified the things `handle` depends on. That is
         * the wrong direction, and it only appeared to work because every
         * AssetSerializer call site registered its edge backwards, so the two
         * errors cancelled. Both were fixed together; do not reintroduce either
         * half on its own.
         *
         * @param handle Asset handle that was updated
         */
        void UpdateDependents(AssetHandle handle);

      private:
        /**
         * @brief Load an asset from file
         * @param metadata Asset metadata containing file path
         * @return Loaded asset or nullptr if failed
         */
        Ref<Asset> LoadAssetFromFile(const AssetMetadata& metadata);

        /**
         * @brief Update asset dependencies when loading
         * @param handle Asset handle
         * @param asset Loaded asset
         */
        void UpdateAssetDependencies(AssetHandle handle, Ref<Asset> asset);

        /**
         * @brief Check if a file has been modified since last load
         * @param metadata Asset metadata to check
         * @return True if file has been modified
         */
        bool IsFileModified(const AssetMetadata& metadata) const;

        /**
         * @brief Scan directory for assets and update registry
         * @param directory Directory to scan
         */
        void ScanDirectoryForAssets(const std::filesystem::path& directory);

        /**
         * @brief Drop loaded registry entries GetRegistrationType no longer registers.
         * An Alembic archive's registration depends on what it holds, so an entry
         * is only as current as the file: a registry written before #1542, or an
         * archive re-exported as curves only while the editor was closed, holds a
         * groom source as a MeshSource.
         */
        void UnregisterGroomSourceArchives();

#if OLO_ASYNC_ASSETS
        /**
         * @brief Auto-import a newly discovered, untracked asset file (filewatch path)
         *
         * Registers metadata for a file the watcher saw appear under the project,
         * persists the registry, and fires an AssetImportedEvent so the editor can
         * surface it live. Called only from OnFileSystemEvent (game thread) after
         * the decision policy resolves to FileWatchAction::Import.
         *
         * @param absolutePath Absolute path of the new file on disk (already verified to exist)
         * @param assetType    Asset type resolved from the file extension
         */
        void AutoImportNewAsset(const std::filesystem::path& absolutePath, AssetType assetType);
#endif

      private:
        // Asset registry for metadata management
        AssetRegistry m_AssetRegistry;

        // How many reloads of each asset failed in a row since its file last loaded.
        // After a failed reload ReloadData leaves LastWriteTime behind, so the file
        // still reads as changed to the polling watcher and to EnsureCurrent, up to
        // kMaxFailedReloadRetries times. Guarded by m_RegistryMutex.
        std::unordered_map<AssetHandle, u32> m_FailedReloadAttempts;
        static constexpr u32 kMaxFailedReloadRetries = 3;

        // Set when Initialize rejected the on-disk registry and could not move it aside:
        // SerializeAssetRegistry then refuses to write, so the rejected file is never overwritten.
        std::atomic<bool> m_RegistryWritesBlocked{ false };

        // Loaded assets cache
        std::unordered_map<AssetHandle, Ref<Asset>> m_LoadedAssets;
        std::unordered_map<AssetHandle, std::array<Ref<Asset>, 2>> m_SceneTextures;
        // Settings changes retire the cache entries. A live scene may still
        // hold one of those views and should continue receiving pixel reloads.
        std::unordered_map<AssetHandle, TArray<WeakRef<Texture2D>>> m_LiveSceneTextures;

        // Memory-only assets (no backing file)
        std::unordered_map<AssetHandle, Ref<Asset>> m_MemoryAssets;

        // Asset dependencies tracking
        std::unordered_map<AssetHandle, std::unordered_set<AssetHandle>> m_AssetDependencies; // asset handle -> assets that it depends on
        std::unordered_map<AssetHandle, std::unordered_set<AssetHandle>> m_AssetDependents;   // asset handle -> assets that depend on it

        // Async asset loading system
        Ref<EditorAssetSystem> m_AssetThread;

        // Shutdown() runs once: an explicit call followed by the destructor's would
        // release this manager's placeholder reference twice and tear the shared
        // placeholder set down under another live manager.
        std::atomic<bool> m_IsShutDown{ false };

        // Thread synchronization
        mutable FSharedMutex m_AssetsMutex;
        mutable FSharedMutex m_RegistryMutex;
        mutable FSharedMutex m_DependenciesMutex;

#if OLO_ASYNC_ASSETS
        // File watching control (using Task System instead of dedicated thread)
        std::atomic<bool> m_ShouldTerminate{ false };
        std::atomic<bool> m_FileWatcherTaskActive{ false };
        std::atomic<u32> m_FileWatcherGeneration{ 0 };

        // Held by every task this manager queues to the game thread; such a task
        // runs only while the gate is open. The queue outlives the manager: Open
        // Project replaces the manager and ~Application destroys it with tasks
        // still queued, and a task that captured `this` alone then ran on a
        // destroyed manager. Shutdown() closes the gate under its mutex, so it
        // also waits out a task that is running on another thread. Recursive,
        // because a task's own body may shut the manager down.
        struct FGameThreadTaskGate
        {
            std::recursive_mutex Mutex;
            bool bOpen = true;
        };
        std::shared_ptr<FGameThreadTaskGate> m_GameThreadTaskGate = std::make_shared<FGameThreadTaskGate>();

        // Queue Body to the game thread, to run only if this manager has not
        // been shut down by then. Body may capture `this`.
        template<typename TaskBody>
        void EnqueueOnGameThread(TaskBody&& Body, const char* DebugName)
        {
            Tasks::EnqueueGameThreadTask(
                [gate = m_GameThreadTaskGate, body = std::forward<TaskBody>(Body)]() mutable
                {
                    const std::lock_guard<std::recursive_mutex> lock(gate->Mutex);
                    if (gate->bOpen)
                    {
                        body();
                    }
                },
                DebugName);
        }

        // Coalesced registry persistence. Auto-import (and any other game-thread
        // path that wants the registry persisted) sets this instead of calling
        // SerializeAssetRegistry() directly; SyncWithAssetThread() flushes it once
        // per frame. A burst of N new files dropped at once therefore produces a
        // single full-registry rewrite, not N. Game-thread-only in practice, but
        // atomic to match the other watcher flags and stay defensive.
        std::atomic<bool> m_RegistryFlushPending{ false };

        // Real-time file watching using filewatch library
        std::unique_ptr<filewatch::FileWatch<std::string>> m_ProjectFileWatcher;

        // Callback for file system events
        void OnFileSystemEvent(const std::string& file, const filewatch::Event change_type);

        // File watcher thread function
        void FileWatcherThreadFunction();
#endif

        // Project path for asset scanning
        std::filesystem::path m_ProjectPath;
        std::filesystem::path m_RegistryPath;
    };

} // namespace OloEngine
