#include "OloEnginePCH.h"
#include "EditorAssetManager.h"

#include "OloEngine/Asset/AssetImporter.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Asset/AssetExtensions.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Localization/LocalizationManager.h"
#include "OloEngine/Gameplay/Inventory/ItemDatabase.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Timer.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/TextureImportSettings.h"
#include "OloEngine/Core/Events/EditorEvents.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Threading/UniqueLock.h"
#include "OloEngine/Threading/SharedLock.h"

#if defined(OLO_WITH_ALEMBIC)
#include "OloEngine/Asset/Interchange/Alembic/AlembicGroomImporter.h"
#endif

#include <algorithm>
#include <cctype>
#include <future>
#include <filesystem>
#include <string_view>

#if OLO_ASYNC_ASSETS
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4068) // unknown pragma 'mark'
#endif
#include "FileWatch.hpp"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace OloEngine
{
    EditorAssetManager::EditorAssetManager()
    {
#if OLO_ASYNC_ASSETS
        m_AssetThread = Ref<EditorAssetSystem>::Create();
#endif

        AssetImporter::Init();
        PlaceholderAssetManager::Initialize();
        OLO_CORE_INFO("Initializing EditorAssetManager");
    }

    EditorAssetManager::~EditorAssetManager()
    {
        Shutdown();
    }

    void EditorAssetManager::Initialize(bool startFileWatcher)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_INFO("EditorAssetManager initialized");

        // Initialize project path early to ensure proper path resolution
        if (Project::GetActive())
        {
            m_ProjectPath = Project::GetProjectDirectory();
            m_RegistryPath = Project::GetAssetRegistryPath();
            OLO_CORE_INFO("EditorAssetManager: Project path initialized to {}", m_ProjectPath.string());
        }
        else
        {
            OLO_CORE_WARN("EditorAssetManager: No active project found during initialization");
        }

        // Load asset registry if it exists
        if (Project::GetActive())
        {
            const auto& registryPath = m_RegistryPath;
            std::error_code ec;
            if (std::filesystem::exists(registryPath, ec) && !ec)
            {
                if (m_AssetRegistry.Deserialize(registryPath))
                {
                    OLO_CORE_INFO("Loaded asset registry from {}", registryPath.string());
                    UnregisterGroomSourceArchives();
                }
                else
                {
                    // The rescan below assigns fresh handles and SerializeAssetRegistry writes
                    // them to registryPath. Move the rejected file aside first so writing the new
                    // registry never destroys the only copy of the handles every scene refers to.
                    auto rejectedPath = registryPath;
                    rejectedPath += ".rejected";
                    std::error_code moveEc;
                    std::filesystem::remove(rejectedPath, moveEc); // an older .rejected is replaced
                    moveEc.clear();
                    std::filesystem::rename(registryPath, rejectedPath, moveEc);
                    if (moveEc)
                    {
                        OLO_CORE_ERROR("Asset registry {} was rejected and could not be moved aside to {} ({}); the "
                                       "registry will NOT be saved this session, so the file is not overwritten. "
                                       "Restore a registry this build reads, or move the file away yourself and "
                                       "reopen the project.",
                                       registryPath.string(), rejectedPath.string(), moveEc.message());
                        m_RegistryWritesBlocked.store(true, std::memory_order_release);
                    }
                    else
                    {
                        OLO_CORE_ERROR("Asset registry {} was rejected and moved to {}. Rebuilding it from the "
                                       "asset-directory scan with NEW handles: scenes' and assets' handle references "
                                       "will not resolve until the original is restored (put a registry this build "
                                       "reads back at {}, e.g. from version control, and reopen the project).",
                                       registryPath.string(), rejectedPath.string(), registryPath.string());
                    }
                    // A rejection can stop part-way through the entries; rescan from empty.
                    m_AssetRegistry.Clear();
                }
            }
            else if (ec)
            {
                OLO_CORE_WARN("Failed to check asset registry existence: {}", ec.message());
            }
            else
            {
                // No additional handling required.
            }

            // Scan project assets directory for any new assets that aren't in the registry
            auto assetDirectory = Project::GetAssetDirectory();
            if (std::filesystem::exists(assetDirectory, ec) && !ec)
            {
                OLO_CORE_INFO("Scanning asset directory for new assets: {}", assetDirectory.string());
                ScanDirectoryForAssets(assetDirectory);
                OLO_CORE_INFO("Asset directory scan completed.");

                // Serialize the updated registry to save any newly discovered assets
                SerializeAssetRegistry();
            }
            else if (ec)
            {
                OLO_CORE_WARN("Failed to check asset directory existence: {}", ec.message());
            }
            else
            {
                // No additional handling required.
            }
        }

#if OLO_ASYNC_ASSETS
        // Start real-time file watcher for the project directory.
        // Opt-out path: callers that don't need hot-reload (test fixtures, headless
        // tools) pass startFileWatcher=false so we don't spawn a background thread that
        // outlives the test and races the FNamedThreadManager singleton's at-exit dtor.
        if (startFileWatcher && !m_ProjectPath.empty())
        {
            OLO_CORE_INFO("Starting real-time file watcher for project: {}", m_ProjectPath.string());
            try
            {
                m_ProjectFileWatcher = std::make_unique<filewatch::FileWatch<std::string>>(
                    m_ProjectPath.string(),
                    [this](const std::string& file, const filewatch::Event change_type)
                    {
                        EnqueueOnGameThread([this, file, change_type]()
                                            { OnFileSystemEvent(file, change_type); }, "AssetFileWatch");
                    });
                OLO_CORE_INFO("Real-time file watcher started successfully");
            }
            catch (const std::exception& e)
            {
                OLO_CORE_ERROR("Failed to start file watcher: {}", e.what());
                OLO_CORE_INFO("Falling back to polling-based file watching using Task System");

                // Use Task System for polling-based file watching instead of dedicated thread
                m_ShouldTerminate.store(false, std::memory_order_relaxed);
                m_FileWatcherTaskActive.store(true, std::memory_order_release);
                u32 currentGeneration = m_FileWatcherGeneration.load(std::memory_order_relaxed);

                Tasks::Launch(
                    "EditorAssetManager_FileWatcher",
                    [this, currentGeneration]()
                    {
                        // Shutdown() bumps m_FileWatcherGeneration to "invalidate any active
                        // task", but nothing ever read the captured generation, so that bump
                        // did nothing and a superseded task still ran the whole watch loop.
                        // The flag is cleared either way: Shutdown() spin-waits on it, so an
                        // early return that skipped the store would hang shutdown instead.
                        if (m_FileWatcherGeneration.load(std::memory_order_acquire) == currentGeneration)
                        {
                            FileWatcherThreadFunction();
                        }
                        m_FileWatcherTaskActive.store(false, std::memory_order_release);
                    },
                    Tasks::ETaskPriority::BackgroundNormal);
            }
        }
#endif
    }

    void EditorAssetManager::InitializeReadOnly()
    {
        if (!Project::GetActive())
            return;

        m_ProjectPath = Project::GetProjectDirectory();
        const auto registry = Project::GetAssetRegistryPath();
        std::error_code error;
        if (std::filesystem::is_regular_file(registry, error) && !m_AssetRegistry.Deserialize(registry))
            m_AssetRegistry.Clear();
        // Leave m_RegistryPath empty so the shutdown and asset-import paths cannot write it.
    }

    bool EditorAssetManager::RegisterProjectCacheArtefacts()
    {
        return RegisterCacheArtefacts(m_AssetRegistry, Project::GetAssetDirectory(), m_ProjectPath).has_value();
    }

    void EditorAssetManager::Shutdown() noexcept
    {
        if (m_IsShutDown.exchange(true))
            return;

#if OLO_ASYNC_ASSETS
        // Close the gate first: every task this manager queued to the game thread
        // is a no-op from here on, including the ones the watcher queues until it
        // is stopped below. Nothing waits for them. Shutdown() runs on the game
        // thread, the only thread that can run them, so the old wait for queued
        // reloads never returned.
        {
            const std::lock_guard<std::recursive_mutex> lock(m_GameThreadTaskGate->Mutex);
            m_GameThreadTaskGate->bOpen = false;
        }

        // Stop asset thread
        if (m_AssetThread)
        {
            m_AssetThread->StopAndWait();
        }

        // Stop real-time file watcher
        if (m_ProjectFileWatcher)
        {
            m_ProjectFileWatcher.reset();
        }

        // Stop polling file watcher (Task System fallback)
        m_ShouldTerminate.store(true, std::memory_order_release);
        m_FileWatcherGeneration.fetch_add(1, std::memory_order_relaxed); // Invalidate any active task

        // Wait for file watcher task to complete
        if (m_FileWatcherTaskActive.load(std::memory_order_acquire))
        {
            OLO_CORE_INFO("EditorAssetManager: Waiting for file watcher task to complete...");
            while (m_FileWatcherTaskActive.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
        }
#endif

        // Save asset registry. Through SerializeAssetRegistry, which refuses while writes are
        // blocked: a direct Serialize here overwrote the rejected registry Initialize could not
        // move aside, the only copy of the handles every scene refers to.
        if (!m_RegistryPath.empty())
            SerializeAssetRegistry();

        // Clear all loaded assets and memory assets
        {
            TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
            m_LoadedAssets.clear();
            m_SceneTextures.clear();
            m_LiveSceneTextures.clear();
            m_MemoryAssets.clear();
        }

        AssetImporter::Shutdown();
        PlaceholderAssetManager::Shutdown();
    }

    AssetType EditorAssetManager::GetAssetType(AssetHandle assetHandle) const noexcept
    {
        if (!IsAssetHandleValid(assetHandle))
            return AssetType::None;

        auto metadata = m_AssetRegistry.GetMetadata(assetHandle);
        if (!metadata.IsValid())
            return AssetType::None;

        return metadata.Type;
    }

    Ref<Asset> EditorAssetManager::GetAsset(AssetHandle assetHandle)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::GetAsset");

        // Check both memory assets and loaded assets under a single lock
        {
            TSharedLock<FSharedMutex> lock(m_AssetsMutex);

            // Check if it's a memory asset first
            if (auto memoryIt = m_MemoryAssets.find(assetHandle); memoryIt != m_MemoryAssets.end())
                return memoryIt->second;

            // Check if already loaded
            auto loadedIt = m_LoadedAssets.find(assetHandle);
            if (loadedIt != m_LoadedAssets.end())
                return loadedIt->second;
        }

        // Load from file
        auto metadata = m_AssetRegistry.GetMetadata(assetHandle);
        if (!metadata.IsValid())
            return nullptr;

        return LoadAssetFromFile(metadata);
    }

    AsyncAssetResult<Asset> EditorAssetManager::GetAssetAsync(AssetHandle assetHandle)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::GetAssetAsync");

        // Check if already loaded first
        {
            TSharedLock<FSharedMutex> lock(m_AssetsMutex);

            // Check memory assets
            if (auto memoryIt = m_MemoryAssets.find(assetHandle); memoryIt != m_MemoryAssets.end())
                return AsyncAssetResult<Asset>{ memoryIt->second, true };

            // Check loaded assets
            auto loadedIt = m_LoadedAssets.find(assetHandle);
            if (loadedIt != m_LoadedAssets.end())
                return AsyncAssetResult<Asset>{ loadedIt->second, true };
        }

        // Get metadata to queue for async loading
        auto metadata = m_AssetRegistry.GetMetadata(assetHandle);
        if (!metadata.IsValid())
            return AsyncAssetResult<Asset>{ nullptr, false };

#if OLO_ASYNC_ASSETS
        // Check if this asset type supports async loading
        if (AssetImporter::SupportsAsyncLoading(metadata.Type))
        {
            // Queue for async loading - will be loaded on background thread
            // and finalized on main thread via SyncWithAssetThread()
            if (m_AssetThread)
            {
                m_AssetThread->QueueAssetLoad(metadata);

                // Return not-ready result; caller should call SyncWithAssetThread() and retry
                return AsyncAssetResult<Asset>{ nullptr, false };
            }
            // If async is supported but the asset thread is not initialized,
            // fall back to synchronous loading below to avoid an infinite retry loop.
        }
#endif

        // Fallback: load synchronously for assets that don't support async
        // or when the asset thread is not available.
        auto asset = LoadAssetFromFile(metadata);
        return AsyncAssetResult<Asset>{ asset, asset != nullptr };
    }

    void EditorAssetManager::AddMemoryOnlyAsset(Ref<Asset> asset)
    {
        if (!asset)
            return;

        TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
        m_MemoryAssets[asset->m_Handle] = asset;

        OLO_CORE_TRACE("Added memory asset: {}", (u64)asset->m_Handle);
    }

    bool EditorAssetManager::ReloadData(AssetHandle assetHandle)
    {
        bool retainedPreviousImage = false;
        return ReloadData(assetHandle, retainedPreviousImage);
    }

    bool EditorAssetManager::ReloadData(AssetHandle assetHandle, bool& retainedPreviousImage)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::ReloadData");
        retainedPreviousImage = false;

        // Capture metadata values under registry lock for thread safety
        AssetMetadata metadata;
        AssetType type;
        std::filesystem::path path;
        {
            TSharedLock<FSharedMutex> lock(m_RegistryMutex);
            metadata = m_AssetRegistry.GetMetadata(assetHandle);
            if (!metadata.IsValid())
            {
                OLO_CORE_ERROR("Cannot reload asset {}: metadata not found", (u64)assetHandle);
                return false;
            }

            // Capture values while under lock to avoid accessing stale metadata later
            type = metadata.Type;
            path = metadata.FilePath;
        }

        // Prefer an in-place refresh for asset types that support it (currently
        // Texture2D). Object-replacing reload (the fallback below) hands back a brand-new
        // object with a new RendererID, but consumers that cached the old Ref<T> — a
        // Material's Ref<Texture2D> members, sprites, decals, UI — keep pointing at the
        // pre-edit object until the whole scene is reloaded. An in-place refresh keeps
        // the same object identity, so every existing Ref sees the new pixels on the
        // next bind (issue #544).
        Ref<Asset> asset;
        bool reloadedInPlace = false; // LoadAssetFromFile sets the status itself; this path does not
        bool failedInPlace = false;
        bool loadFailed = false; // fell back to the placeholder
        if (type == AssetType::Texture2D && !TextureSerializer::IsCookedSource(path))
        {
            Ref<Asset> existing;
            TArray<Ref<Texture2D>> sceneTextures;
            {
                TSharedLock<FSharedMutex> lock(m_AssetsMutex);
                if (auto it = m_LoadedAssets.find(assetHandle); it != m_LoadedAssets.end())
                    existing = it->second;
                if (auto it = m_LiveSceneTextures.find(assetHandle); it != m_LiveSceneTextures.end())
                {
                    for (const auto& live : it->second)
                        if (auto variant = live.Lock())
                            sceneTextures.Add(MoveTemp(variant));
                }
            }

            // The registry is authoritative even for async-loaded textures
            // whose GPU object does not store a source path.
            const auto source = GetFileSystemPath(metadata);
            const auto reloadTexture = [&](const Ref<Texture2D>& texture)
            {
                const bool accepted = Texture2D::ReloadInPlace(texture, source);
                if (!accepted)
                {
                    failedInPlace = true;
                    retainedPreviousImage |= texture->IsLoaded();
                }
                return accepted;
            };
            for (const auto& variant : sceneTextures)
                (void)reloadTexture(variant);

            if (auto texture = existing.As<Texture2D>();
                texture && texture->GetHandle() == assetHandle &&
                !IsCompressedFormat(texture->GetSpecification().Format))
            {
                // Keep this object in the cache even when the edit is invalid.
                // The next valid edit must update the same material bindings.
                asset = existing;
                reloadedInPlace = reloadTexture(texture);
            }
            else if (!sceneTextures.IsEmpty() && (!existing || PlaceholderAssetManager::IsPlaceholderAsset(existing)))
            {
                // A slot-only source can reload its live views without
                // eagerly allocating a second, canonical GPU texture.
                asset = sceneTextures[0];
                reloadedInPlace = !failedInPlace;
            }
        }

        if (!asset)
        {
            // Remove from cache to force reload
            {
                TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
                m_LoadedAssets.erase(assetHandle);
            }

            // Reload asset
            asset = LoadAssetFromFile(metadata);
        }

        if (!asset)
        {
            OLO_CORE_ERROR("Failed to reload asset: {}", path.string());

            // Load a safe placeholder asset instead of failing completely
            auto placeholderAsset = AssetManager::GetPlaceholderAsset(type);
            if (placeholderAsset)
            {
                // The manager shares one placeholder per type. Keep the requested
                // handle in the cache key and leave the shared object unchanged. Not one
                // made without a graphics device: it would stay empty once one is there.
                if (PlaceholderAssetManager::MayKeepPlaceholder(type))
                {
                    TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
                    m_LoadedAssets[assetHandle] = placeholderAsset;
                }

                // Set status to Failed (we could add a new FailedWithPlaceholder status in the future)
                SetAssetStatus(assetHandle, AssetStatus::Failed);
                loadFailed = true;

                OLO_CORE_WARN("Asset reload failed, substituted with placeholder: {} -> {} (Type: {})",
                              path.string(), (u64)assetHandle, AssetUtils::AssetTypeToString(type));

                // Continue with normal workflow even with placeholder
                asset = placeholderAsset;
            }
            else
            {
                OLO_CORE_ERROR("Failed to create placeholder asset for type: {}", AssetUtils::AssetTypeToString(type));
                SetAssetStatus(assetHandle, AssetStatus::Failed);
                return false;
            }
        }

        // Update LastWriteTime to prevent continuous reloads, and the status of an
        // in-place refresh. Onto the entry as it stands NOW, at its current path:
        // the copy taken above predates the reload, so writing it back undid the
        // Failed status set for a placeholder and any move made meanwhile.
        // Not saved: the .oar stores neither LastWriteTime nor the load status
        // (#1644), so a reload changes nothing the file holds.
        //
        // A reload that failed keeps the old LastWriteTime for a few attempts, so the
        // file still reads as changed: the polling watcher (the fallback when the
        // native one cannot start) tries again on its next pass, as does an explicit
        // EnsureCurrent. The native watcher reloads only on a filesystem event, so
        // there the retry waits for the file's next change. After
        // kMaxFailedReloadRetries failures in a row the time is recorded and the
        // retries stop until the next edit.
        {
            TUniqueLock<FSharedMutex> lock(m_RegistryMutex);
            AssetMetadata current = m_AssetRegistry.GetMetadata(assetHandle);
            if (current.IsValid())
            {
                std::error_code ec;
                const auto lastWriteTime = std::filesystem::last_write_time(m_ProjectPath / current.FilePath, ec);
                // LoadAssetFromFile hands back the shared placeholder itself on a failed
                // load, so the object tells, not only the branch above.
                const bool reloadFailed = loadFailed || failedInPlace || PlaceholderAssetManager::IsPlaceholderAsset(asset);
                bool recordTime = true;
                if (reloadFailed)
                {
                    const u32 attempts = ++m_FailedReloadAttempts[assetHandle];
                    recordTime = attempts >= kMaxFailedReloadRetries;
                    if (recordTime)
                    {
                        m_FailedReloadAttempts.erase(assetHandle);
                        OLO_CORE_WARN("Asset {} failed to reload {} times in a row; not retrying until the file changes again",
                                      current.FilePath.string(), attempts);
                    }
                    else
                    {
                        OLO_CORE_WARN("Asset {} failed to reload (attempt {} of {}); it still reads as changed, so the polling watcher, "
                                      "EnsureCurrent or the file's next change event tries again",
                                      current.FilePath.string(), attempts, kMaxFailedReloadRetries);
                    }
                }
                else
                {
                    m_FailedReloadAttempts.erase(assetHandle);
                }
                if (ec)
                {
                    OLO_CORE_WARN("Failed to update LastWriteTime for asset {}: {}", current.FilePath.string(), ec.message());
                }
                else if (recordTime)
                {
                    current.LastWriteTime = lastWriteTime;
                }
                if (failedInPlace)
                {
                    current.Status = AssetStatus::Failed;
                }
                else if (reloadedInPlace)
                {
                    current.Status = AssetStatus::Loaded;
                }
                m_AssetRegistry.UpdateMetadata(assetHandle, current);
            }
        }

        if (failedInPlace)
        {
            OLO_CORE_WARN("Texture reload failed for '{}' (last usable image retained: {})", path.string(), retainedPreviousImage);
            return false;
        }
        if (type == AssetType::Texture2D && PlaceholderAssetManager::IsPlaceholderAsset(asset))
            return false;

        // Track reload generation for stale-handle detection
        IncrementAssetGeneration(assetHandle);

        // Notify the assets that DEPEND ON this one that it has been updated --
        // a material whose texture was reloaded, a static mesh whose mesh source
        // changed. This used to be preceded by an UpdateDependencies(assetHandle)
        // call that walked m_AssetDependencies (what this asset depends on) and
        // notified THOSE, which was the wrong direction; it only worked because
        // the serializers registered every edge backwards, so the two errors
        // cancelled. Both are fixed together, because fixing either alone breaks
        // hot-reload notification.
        UpdateDependents(assetHandle);

        // Notify listeners via engine event system (on main thread)
        {
            Tasks::EnqueueGameThreadTask(
                [assetHandle, type, path]() mutable
                {
                    // TryGet, not Get: this task outlives the call that queued it by
                    // design, and nothing guarantees an Application is alive when the
                    // game thread finally drains it. Application::Get() is
                    // `*s_Instance`, so in a host that has none — the test binary,
                    // which never runs Application::Run and therefore never drains
                    // this queue either — the task sits in the process-wide named-
                    // thread queue until some later ProcessAll() executes it and
                    // dereferences null. That is an access violation attributed to
                    // whichever unrelated test happened to drain the queue.
                    if (auto* app = Application::TryGet())
                    {
                        AssetReloadedEvent evt(assetHandle, type, path);
                        app->OnEvent(evt);
                    }
                },
                "AssetReloadedEvent");
        }

        OLO_CORE_INFO("Reloaded asset: {}", path.string());
        return true;
    }

    void EditorAssetManager::ReloadDataAsync(AssetHandle assetHandle)
    {
#if OLO_ASYNC_ASSETS
        // Use Task System for proper async reloading
        // Note: ReloadData contains OpenGL operations via asset loading, so we must
        // submit the actual reload to the main thread. The "async" part is that we
        // don't block the caller - the reload happens later on the main thread.
        EnqueueOnGameThread(
            [this, assetHandle]()
            {
                if (!ReloadData(assetHandle))
                {
                    OLO_CORE_WARN_TAG("AssetManager", "Async reload failed for asset {}", static_cast<u64>(assetHandle));
                }
            },
            "AssetReloadAsync");
#else
        // Synchronous fallback when async assets are disabled
        if (!ReloadData(assetHandle))
        {
            OLO_CORE_WARN_TAG("AssetManager", "Reload failed for asset {}", static_cast<u64>(assetHandle));
        }
#endif
    }

    bool EditorAssetManager::EnsureCurrent(AssetHandle assetHandle)
    {
        auto metadata = m_AssetRegistry.GetMetadata(assetHandle);
        if (!metadata.IsValid())
            return false;

        // Convert to absolute path before checking existence, handling already-absolute paths
        std::filesystem::path absolutePath = metadata.FilePath.is_absolute() ? metadata.FilePath : (m_ProjectPath / metadata.FilePath);

        // Check if file exists before checking modification time using error_code to avoid exceptions
        std::error_code ec;
        if (!std::filesystem::exists(absolutePath, ec))
        {
            if (ec)
            {
                OLO_CORE_WARN("Error checking asset file existence for {}: {}", metadata.FilePath.string(), ec.message());
            }
            else
            {
                OLO_CORE_WARN("Asset file does not exist: {}", absolutePath.string());
            }
            return false;
        }

        // Check if file has been modified using error_code to avoid exceptions
        auto lastWriteTime = std::filesystem::last_write_time(absolutePath, ec);
        if (ec)
        {
            OLO_CORE_WARN("Error getting last write time for {}: {}", absolutePath.string(), ec.message());
            return false;
        }

        if (lastWriteTime > metadata.LastWriteTime)
        {
            return ReloadData(assetHandle);
        }

        return true;
    }

    bool EditorAssetManager::EnsureAllLoadedCurrent()
    {
        // First, collect all asset handles to check
        std::vector<AssetHandle> assetHandles;
        {
            TSharedLock<FSharedMutex> lock(m_AssetsMutex);
            assetHandles.reserve(m_LoadedAssets.size());
            for (const auto& [handle, asset] : m_LoadedAssets)
            {
                assetHandles.push_back(handle);
            }
        }

        // Now check each asset without holding the mutex
        bool allCurrent = true;
        for (const auto& handle : assetHandles)
        {
            if (!EnsureCurrent(handle))
                allCurrent = false;
        }

        return allCurrent;
    }

    bool EditorAssetManager::IsAssetHandleValid(AssetHandle assetHandle) const noexcept
    {
        return m_AssetRegistry.Exists(assetHandle);
    }

    Ref<Asset> EditorAssetManager::GetMemoryAsset(AssetHandle handle) const
    {
        TSharedLock<FSharedMutex> lock(m_AssetsMutex);
        auto it = m_MemoryAssets.find(handle);
        return (it != m_MemoryAssets.end()) ? it->second : nullptr;
    }

    bool EditorAssetManager::IsAssetLoaded(AssetHandle handle) const noexcept
    {
        TSharedLock<FSharedMutex> lock(m_AssetsMutex);
        return m_LoadedAssets.find(handle) != m_LoadedAssets.end();
    }

    bool EditorAssetManager::IsAssetValid(AssetHandle handle) const noexcept
    {
        return IsAssetHandleValid(handle);
    }

    bool EditorAssetManager::IsAssetMissing(AssetHandle handle) const noexcept
    {
        auto metadata = m_AssetRegistry.GetMetadata(handle);
        if (!metadata.IsValid())
            return true;

        // Resolve file path to absolute path relative to project root
        std::filesystem::path absolutePath = m_ProjectPath / metadata.FilePath;

        // Use error_code overload to safely check existence without throwing exceptions
        std::error_code ec;
        bool exists = std::filesystem::exists(absolutePath, ec);

        if (ec)
        {
            OLO_CORE_WARN("Error checking asset existence for {}: {}", absolutePath.string(), ec.message());
            return true; // Assume missing if we can't check
        }

        return !exists;
    }

    bool EditorAssetManager::IsMemoryAsset(AssetHandle handle) const noexcept
    {
        TSharedLock<FSharedMutex> lock(m_AssetsMutex);
        return m_MemoryAssets.find(handle) != m_MemoryAssets.end();
    }

    bool EditorAssetManager::IsPhysicalAsset(AssetHandle handle) const noexcept
    {
        return IsAssetHandleValid(handle) && !IsMemoryAsset(handle);
    }

    void EditorAssetManager::RemoveAsset(AssetHandle handle)
    {
        // Remove from registry
        m_AssetRegistry.RemoveAsset(handle);

        // Remove from loaded assets and memory assets
        {
            TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
            m_LoadedAssets.erase(handle);
            m_SceneTextures.erase(handle);
            m_LiveSceneTextures.erase(handle);
            m_MemoryAssets.erase(handle);
        }

        // Remove dependencies
        DeregisterDependencies(handle);

        // Remove stale generation counter
        ResetAssetGeneration(handle);

        OLO_CORE_TRACE("Removed asset: {}", (u64)handle);
    }

    void EditorAssetManager::UnloadLoadedAssets()
    {
        std::unordered_map<AssetHandle, Ref<Asset>> released;
        decltype(m_SceneTextures) releasedSceneTextures;
        {
            TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
            released.swap(m_LoadedAssets);
            releasedSceneTextures.swap(m_SceneTextures);
        }
        // Destroyed outside the lock: an asset destructor may reach back into the
        // manager (dependency deregistration, GPU resource release).
        OLO_CORE_TRACE("Unloaded {} loaded assets (registry kept)", released.size());
        released.clear();
    }

    void EditorAssetManager::RegisterDependency(AssetHandle handle, AssetHandle dependency)
    {
        TUniqueLock<FSharedMutex> lock(m_DependenciesMutex);

        OLO_CORE_ASSERT(handle != 0, "Cannot register dependency for invalid asset handle");

        // Ensure there is an entry in m_AssetDependencies for handle (creates if needed)
        auto& dependencySet = m_AssetDependencies[handle];

        // Return early if dependency is invalid
        if (dependency == 0)
            return;

        // Asset 'handle' depends on 'dependency'
        dependencySet.insert(dependency);
        // Asset 'dependency' is depended on by 'handle'
        m_AssetDependents[dependency].insert(handle);
    }

    void EditorAssetManager::DeregisterDependency(AssetHandle handle, AssetHandle dependency)
    {
        TUniqueLock<FSharedMutex> lock(m_DependenciesMutex);
        if (dependency != 0)
        {
            // Remove 'dependency' from what 'handle' depends on
            m_AssetDependencies[handle].erase(dependency);
            // Remove 'handle' from what depends on 'dependency'
            m_AssetDependents[dependency].erase(handle);
        }
    }

    void EditorAssetManager::DeregisterDependencies(AssetHandle handle)
    {
        TUniqueLock<FSharedMutex> lock(m_DependenciesMutex);

        // Find all dependencies this asset has
        if (auto it = m_AssetDependencies.find(handle); it != m_AssetDependencies.end())
        {
            // For each dependency, remove this asset from its dependents list
            for (AssetHandle dependency : it->second)
            {
                m_AssetDependents[dependency].erase(handle);
            }
            // Remove this asset's dependency list
            m_AssetDependencies.erase(it);
        }

        // Also remove this asset from being a dependent of anything
        // (This handles cases where this asset was incorrectly registered)
        for (auto& [depHandle, dependents] : m_AssetDependents)
        {
            dependents.erase(handle);
        }
    }

    void EditorAssetManager::UpdateDependents(AssetHandle handle)
    {
        std::unordered_set<AssetHandle> dependents;
        {
            TSharedLock<FSharedMutex> lock(m_DependenciesMutex);
            if (auto it = m_AssetDependents.find(handle); it != m_AssetDependents.end())
                dependents = it->second;
        }

        for (AssetHandle dependent : dependents)
        {
            if (IsAssetLoaded(dependent))
            {
                Ref<Asset> asset = GetAsset(dependent);
                if (asset)
                {
                    OLO_CORE_TRACE("Notifying dependent asset {} of dependency {} update",
                                   (u64)dependent, (u64)handle);
                    asset->OnDependencyUpdated(handle);
                }
            }
        }
    }

    std::unordered_set<AssetHandle> EditorAssetManager::GetDependencies(AssetHandle handle) const
    {
        TSharedLock<FSharedMutex> lock(m_DependenciesMutex);
        auto it = m_AssetDependencies.find(handle);
        return (it != m_AssetDependencies.end()) ? it->second : std::unordered_set<AssetHandle>{};
    }

    std::unordered_map<AssetHandle, std::unordered_set<AssetHandle>> EditorAssetManager::GetAllDependencies() const
    {
        TSharedLock<FSharedMutex> lock(m_DependenciesMutex);
        return m_AssetDependencies; // copy under lock for lock-free iteration by the caller
    }

    std::unordered_set<AssetHandle> EditorAssetManager::GetAllAssetsWithType(AssetType type) const
    {
        std::unordered_set<AssetHandle> result;

        // Check loaded assets
        {
            TSharedLock<FSharedMutex> lock(m_AssetsMutex);
            for (const auto& [handle, asset] : m_LoadedAssets)
            {
                if (asset && asset->GetAssetType() == type)
                    result.insert(handle);
            }

            // Check memory assets
            for (const auto& [handle, asset] : m_MemoryAssets)
            {
                if (asset && asset->GetAssetType() == type)
                    result.insert(handle);
            }
        }

        // Check asset registry metadata
        {
            TSharedLock<FSharedMutex> lock(m_RegistryMutex);
            auto registryHandles = m_AssetRegistry.GetAssetHandlesOfType(type);
            result.insert(registryHandles.begin(), registryHandles.end());
        }

        return result;
    }

    AssetType EditorAssetManager::GetRegistrationType(const std::filesystem::path& absolutePath)
    {
        const AssetType type = AssetExtensions::GetAssetTypeFromPath(absolutePath.string());
#if defined(OLO_WITH_ALEMBIC)
        std::string extension = absolutePath.extension().string();
        std::ranges::transform(extension, extension.begin(), [](unsigned char c)
                               { return static_cast<char>(std::tolower(c)); });
        if (type == AssetType::MeshSource && extension == ".abc")
        {
            const AlembicGroomImporter::ArchiveContent content = AlembicGroomImporter::InspectArchive(absolutePath);
            if (content.Curves && !content.Polygons)
            {
                return AssetType::None;
            }
        }
#endif
        return type;
    }

    std::optional<sizet> EditorAssetManager::RegisterCacheArtefacts(AssetRegistry& registry,
                                                                    const std::filesystem::path& assetDirectory,
                                                                    const std::filesystem::path& projectPath)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::RegisterCacheArtefacts");

        // A path that does not exist (or a file deleted mid-walk: the cook renames its temp file)
        // holds no cache artefact. Any other status error leaves the walk incomplete, and a pack
        // built from it would miss cooked textures without a word.
        const auto isGone = [](const std::error_code& error)
        { return error == std::errc::no_such_file_or_directory; };
        const auto walkFailed = [&assetDirectory](const std::filesystem::path& where, const std::error_code& error)
        {
            OLO_CORE_ERROR("EditorAssetManager::RegisterCacheArtefacts - could not walk {} (at {}): {}; cache "
                           "artefacts after that point are not registered",
                           assetDirectory.string(), where.string(), error.message());
            return std::optional<sizet>{};
        };

        sizet registered = 0;
        std::error_code ec;
        const bool isDirectory = std::filesystem::is_directory(assetDirectory, ec);
        if (ec && !isGone(ec))
            return walkFailed(assetDirectory, ec);
        if (!isDirectory)
            return 0;

        // An asset directory that itself sits under a `cache` directory makes every file in it a
        // cache artefact, which the lexical test below (relative to the asset directory) cannot see.
        const bool assetDirectoryIsCache =
            AssetRegistry::IsCacheArtefact(MakeRegistryKey(assetDirectory / "x", projectPath));

        for (auto it = std::filesystem::recursive_directory_iterator(assetDirectory, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            std::error_code fileEc;
            const bool isFile = it->is_regular_file(fileEc);
            if (fileEc && !isGone(fileEc))
                return walkFailed(it->path(), fileEc);
            if (!isFile)
                continue;
            // Lexical first: almost every file in a project is authored, and MakeRegistryKey
            // canonicalises (two syscalls a file).
            if (!assetDirectoryIsCache && !AssetRegistry::IsCacheArtefact(it->path().lexically_relative(assetDirectory)))
                continue;
            // A build running beside a cook must not pack a half-written file.
            if (AssetRegistry::IsInFlightCookFile(it->path()))
                continue;

            const std::filesystem::path key = MakeRegistryKey(it->path(), projectPath);
            if (!AssetRegistry::IsCacheArtefact(key))
                continue;
            const AssetType type = GetRegistrationType(it->path());
            if (type == AssetType::None)
                continue;

            AssetMetadata metadata;
            metadata.Handle = AssetRegistry::CacheArtefactHandle(key);
            metadata.FilePath = key;
            metadata.Type = type;
            metadata.LastWriteTime = std::filesystem::last_write_time(it->path(), fileEc);
            if (registry.AddAsset(metadata))
                ++registered;
        }
        if (ec)
            return walkFailed(assetDirectory, ec);
        return registered;
    }

    Ref<Texture2D> EditorAssetManager::ImportTexture(const std::filesystem::path& filepath, bool srgb)
    {
        const auto handle = ImportAsset(filepath);
        if (handle == 0 || GetAssetType(handle) != AssetType::Texture2D)
            return nullptr;

        // A scene can be saved or packed immediately after the drop. Make the
        // registry entry durable before the inspector can assign the handle.
        if (!SerializeAssetRegistry())
            return nullptr;

        return GetSceneTexture(handle, srgb).As<Texture2D>();
    }

    Ref<Asset> EditorAssetManager::GetSceneTexture(AssetHandle handle, bool srgb)
    {
        const auto metadata = GetMetadata(handle);
        if (!metadata.IsValid() || TextureSerializer::IsCookedSource(metadata.FilePath))
            return GetAsset(handle); // A cooked container already fixes the format and mip chain.
        if (metadata.Type != AssetType::Texture2D)
            return nullptr;

        {
            TSharedLock<FSharedMutex> lock(m_AssetsMutex);
            if (const auto it = m_SceneTextures.find(handle); it != m_SceneTextures.end() && it->second[srgb])
                return it->second[srgb];
        }

        auto texture = TextureSerializer::LoadSceneTexture(GetFileSystemPath(metadata), metadata, srgb);
        if (!texture)
            return nullptr;
        TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
        auto& cached = m_SceneTextures[handle][srgb];
        if (!cached)
        {
            cached = texture;
            auto& live = m_LiveSceneTextures[handle];
            live.RemoveAll([](const auto& entry)
                           { return !entry.IsValid(); });
            live.Add(WeakRef<Texture2D>(texture));
        }
        return cached;
    }

    AssetHandle EditorAssetManager::ImportAsset(const std::filesystem::path& filepath)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::ImportAsset");

        // Normalize to an absolute path. A relative input is project-relative
        // ("Assets/Textures/Foo.png"), the documented contract
        // (SceneSerializer::LoadSceneTexture resolves scene texture paths against the
        // project asset root). The older project-PREFIXED spelling
        // ("SandboxProject/Assets/Textures/Foo.png") is no longer tolerated (#1496):
        // checked-in content was migrated to the project-relative form.
        // Try the project-relative form first, and only then fall back to plain
        // std::filesystem::absolute() (cwd-relative). Resolving unconditionally against
        // cwd (the pre-#887 behaviour) silently walked a project-relative input into the
        // engine's own OloEditor/assets/ tree instead whenever a same-named file happened
        // to exist there too — found, but keyed under a bogus "../assets/..." relative
        // path that never matched a subsequent correctly-spelled lookup, and whose own
        // load then failed because *that* path isn't valid from cwd either.
        std::filesystem::path absolutePath;
        if (filepath.is_absolute())
        {
            absolutePath = filepath;
        }
        else
        {
            std::filesystem::path projectRelative = m_ProjectPath / filepath;
            std::error_code existsEc;
            if (std::filesystem::exists(projectRelative, existsEc) && !existsEc)
            {
                absolutePath = projectRelative;
            }
            else
            {
                absolutePath = std::filesystem::absolute(filepath);
            }
        }

        // Use error_code overload to handle filesystem errors gracefully
        std::error_code ec;
        if (!std::filesystem::exists(absolutePath, ec))
        {
            if (ec)
            {
                OLO_CORE_ERROR("Error checking file existence for {}: {}", filepath.string(), ec.message());
            }
            else
            {
                OLO_CORE_ERROR("Cannot import asset: file does not exist: {}", filepath.string());
            }
            return 0;
        }

        AssetType type = AssetExtensions::GetAssetTypeFromPath(filepath.string());
        if (type == AssetType::None)
        {
            OLO_CORE_ERROR("Cannot import asset: unsupported file type: {}", filepath.string());
            return 0;
        }
        if (GetRegistrationType(absolutePath) == AssetType::None)
        {
            OLO_CORE_INFO("Not registering {}: it holds only curves, so it is a groom source; Import as Groom "
                          "cooks it into the .ologroom the registry holds",
                          filepath.string());
            return 0;
        }

        // Convert to project-relative path
        std::filesystem::path relativePath = GetRelativePath(absolutePath);

        // A cooked texture still being written (the startup scan or the file watcher can see it
        // before the cook renames it into place): it disappears in a moment, so never register it.
        if (AssetRegistry::IsInFlightCookFile(relativePath))
        {
            OLO_CORE_TRACE("Not importing {}: a cook is still writing it", relativePath.string());
            return 0;
        }

        // Check if already imported
        if (AssetHandle existingHandle = m_AssetRegistry.GetHandleFromPath(relativePath); existingHandle != 0)
        {
            OLO_CORE_TRACE("Asset already imported: {}", relativePath.string());
            return existingHandle;
        }

        // Create metadata. A cache artefact (a cooked embedded texture under Assets/cache/)
        // takes the handle derived from its path: it is never written to the registry file
        // (#1664), so the next session, the pack cook and the .omesh that recorded the handle
        // all have to arrive at the same one on their own. An authored file takes a random
        // handle, never the next value of a counter: a counter rebuilt from the registry file
        // would hand out again a handle that was dropped with an older file's cache entry.
        AssetMetadata metadata;
        metadata.Handle = AssetRegistry::HandleForNewEntry(relativePath);
        metadata.FilePath = relativePath;
        metadata.Type = type;

        // Stamped from the RESOLVED path, not from the caller's spelling. `filepath`
        // may be project-relative, and this call resolves a relative path against the
        // process working directory — which is the project's parent in the editor and
        // anything at all elsewhere. Every such read failed and stored the epoch, and
        // an epoch timestamp is never "current", so EnsureCurrent and the watcher scan
        // both force a reload of that asset on every check. `absolutePath` is the path
        // the existence check three lines above already passed.
        // Use error_code overload to avoid exceptions (reuse existing ec variable)
        metadata.LastWriteTime = std::filesystem::last_write_time(absolutePath, ec);
        if (ec)
        {
            OLO_CORE_WARN("Failed to get last write time for asset {}: {}", absolutePath.string(), ec.message());
            metadata.LastWriteTime = std::filesystem::file_time_type{}; // Default/empty timestamp
        }

        // Register in registry
        if (!m_AssetRegistry.AddAsset(metadata))
        {
            OLO_CORE_ERROR("Cannot import asset: the registry refused {} (see the error above)", relativePath.string());
            return 0;
        }

        OLO_CORE_INFO("Imported asset: {} -> {}", filepath.string(), (u64)metadata.Handle);
        return metadata.Handle;
    }

    void EditorAssetManager::SyncWithAssetThread() noexcept
    {
#if OLO_ASYNC_ASSETS
        // Centralized, once-per-frame registry flush. Auto-import marks the
        // registry dirty (m_RegistryFlushPending) instead of writing per file;
        // here we coalesce a frame's worth of imports into a single disk write.
        // Done before the m_AssetThread early-return so a pending flush can't be
        // dropped, and exchange()d so an import that arrives after this point just
        // flushes next frame. SerializeAssetRegistry() is internally noexcept.
        if (m_RegistryFlushPending.exchange(false, std::memory_order_acq_rel))
        {
            SerializeAssetRegistry();
        }

        if (!m_AssetThread)
            return;

        OLO_PROFILER_SCOPE("EditorAssetManager::SyncWithAssetThread");

        // Events collected during integration are dispatched after locks are released,
        // so listeners can call back into the asset manager without risking deadlock.
        struct PendingLoadEvent
        {
            AssetHandle Handle;
            AssetType Type;
            std::filesystem::path Path;
        };
        std::vector<PendingLoadEvent> loadedEvents;

        // First, process raw assets that need GPU finalization (main thread work)
        std::vector<PendingRawAsset> rawAssets;
        if (m_AssetThread->RetrievePendingRawAssets(rawAssets))
        {
            for (auto& pending : rawAssets)
            {
                if (pending.Metadata.Type == AssetType::Texture2D)
                {
                    const auto current = GetMetadata(pending.Metadata.Handle);
                    if (!current.IsValid() || current.Type != pending.Metadata.Type ||
                        current.FilePath != pending.Metadata.FilePath ||
                        current.LastWriteTime != pending.Metadata.LastWriteTime)
                        continue;
                    TSharedLock<FSharedMutex> lock(m_AssetsMutex);
                    if (const auto it = m_LoadedAssets.find(pending.Metadata.Handle);
                        it != m_LoadedAssets.end() && it->second && it->second->GetHandle() == pending.Metadata.Handle)
                    {
                        // A late raw decode must not replace a texture that
                        // has already been integrated or loaded synchronously.
                        continue;
                    }
                }

                Ref<Asset> asset;
                if (AssetImporter::FinalizeFromRawData(pending.Metadata, pending.RawData, asset))
                {
                    // Successfully finalized - cache the asset
                    {
                        TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
                        m_LoadedAssets[pending.Metadata.Handle] = asset;
                    }

                    // Update asset status to Loaded in registry
                    {
                        TUniqueLock<FSharedMutex> registryLock(m_RegistryMutex);
                        auto metadata = m_AssetRegistry.GetMetadata(pending.Metadata.Handle);
                        if (metadata.IsValid())
                        {
                            metadata.Status = AssetStatus::Loaded;
                            m_AssetRegistry.UpdateMetadata(pending.Metadata.Handle, metadata);
                        }
                    }

                    loadedEvents.push_back({ pending.Metadata.Handle, pending.Metadata.Type, pending.Metadata.FilePath });

                    OLO_CORE_TRACE("SyncWithAssetThread: Finalized GPU resources for asset {}",
                                   (u64)pending.Metadata.Handle);
                }
                else
                {
                    OLO_CORE_ERROR("SyncWithAssetThread: Failed to finalize GPU resources for asset {}",
                                   (u64)pending.Metadata.Handle);
                    SetAssetStatus(pending.Metadata.Handle, AssetStatus::Failed);
                }
            }

            OLO_CORE_TRACE("SyncWithAssetThread: Finalized {} raw assets on main thread", rawAssets.size());
        }

        // Then, retrieve assets that were fully loaded (without async path)
        std::vector<EditorAssetLoadResponse> freshAssets;
        if (m_AssetThread->RetrieveReadyAssets(freshAssets))
        {
            // Integrate ready assets into the main asset manager.
            //
            // The two locks are taken in SEPARATE scopes, never nested — the same
            // shape the raw-asset branch above already uses. This file now has no
            // lock nesting at all: m_AssetsMutex, m_RegistryMutex and
            // m_DependenciesMutex are each acquired and released on their own, so
            // there is no lock ORDER to get wrong and no ABBA to audit. That was
            // already true everywhere except right here, where m_RegistryMutex was
            // taken inside m_AssetsMutex once per ready asset.
            // Only the handles integrated HERE — loadedEvents may already carry
            // entries from the raw-asset branch above, whose status this function
            // has set already.
            std::vector<AssetHandle> integratedHandles;
            {
                TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
                for (const auto& response : freshAssets)
                {
                    if (response.AssetRef)
                    {
                        m_LoadedAssets[response.Metadata.Handle] = response.AssetRef;
                        OLO_CORE_TRACE("SyncWithAssetThread: Integrated asset {} from async load",
                                       (u64)response.Metadata.Handle);

                        integratedHandles.push_back(response.Metadata.Handle);
                        loadedEvents.push_back({ response.Metadata.Handle, response.Metadata.Type, response.Metadata.FilePath });
                    }
                }
            }

            // Update asset status to Loaded in the registry, outside m_AssetsMutex.
            if (!integratedHandles.empty())
            {
                TUniqueLock<FSharedMutex> registryLock(m_RegistryMutex);
                for (const AssetHandle integrated : integratedHandles)
                {
                    auto metadata = m_AssetRegistry.GetMetadata(integrated);
                    if (metadata.IsValid())
                    {
                        metadata.Status = AssetStatus::Loaded;
                        m_AssetRegistry.UpdateMetadata(integrated, metadata);
                    }
                }
            }

            OLO_CORE_TRACE("SyncWithAssetThread: Integrated {} assets from async loading", freshAssets.size());
        }

        // Fire AssetLoadedEvent for listeners — done after locks release so handlers
        // can safely call back into the asset manager. SyncWithAssetThread is already
        // running on the main thread, so the dispatch is in-line (no task hop).
        if (!loadedEvents.empty())
        {
            if (Application* app = Application::TryGet())
            {
                for (const auto& evtData : loadedEvents)
                {
                    AssetLoadedEvent evt(evtData.Handle, evtData.Type, evtData.Path);
                    app->OnEvent(evt);
                }
            }
        }

        // Log telemetry information
        sizet totalProcessed = rawAssets.size() + freshAssets.size();
        if (totalProcessed > 0)
        {
            auto [queued, loaded, failed, queueLength] = m_AssetThread->GetTelemetry();
            OLO_CORE_TRACE("Asset Thread Telemetry - Queued: {}, Loaded: {}, Failed: {}, Queue Length: {}",
                           queued, loaded, failed, queueLength);
        }
#else
        // In synchronous mode, this is a no-op
#endif
    }

    Ref<Asset> EditorAssetManager::LoadAssetFromFile(const AssetMetadata& metadata)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::LoadAsset");

        if (!metadata.IsValid())
        {
            OLO_CORE_ERROR("Cannot load asset: invalid metadata");
            SetAssetStatus(metadata.Handle, AssetStatus::Invalid);
            return AssetManager::GetPlaceholderAsset(metadata.Type);
        }

        std::error_code existsEc;
        if (auto absolutePath = m_ProjectPath / metadata.FilePath; !std::filesystem::exists(absolutePath, existsEc) || existsEc)
        {
            // Warn ONCE per handle (issue #694). A registered-but-absent asset is resolved
            // again on every frame that references it — nothing caches the substituted
            // placeholder, deliberately, so that fetching the file mid-session still picks
            // it up — and VirtualGeometryStress.olo references its un-fetched dragon from
            // 24 entities, so this printed ~24 lines per frame and buried everything else.
            // "Degrades gracefully" has to mean one legible message, not a flood. Same
            // warned-set idiom as AssetManager::ResolveAssetOrPlaceholder and Scene's
            // virtual-mesh loop.
            static FMutex s_MissingFileMutex;
            static std::unordered_set<AssetHandle> s_ReportedMissingFiles;
            bool firstReport = false;
            {
                TUniqueLock<FMutex> lock(s_MissingFileMutex);
                firstReport = s_ReportedMissingFiles.insert(metadata.Handle).second;
            }

            if (firstReport)
            {
                OLO_CORE_ERROR("Cannot load asset: file does not exist: {}. If this is an opt-in asset that is "
                               "deliberately not committed, fetch it with scripts\\Fetch-Assets.ps1 (see "
                               "scripts/assets/asset-manifest.json). Reported once per asset handle.",
                               metadata.FilePath.string());
            }

            SetAssetStatus(metadata.Handle, AssetStatus::Missing);
            return AssetManager::GetPlaceholderAsset(metadata.Type);
        }

        // Set loading status
        SetAssetStatus(metadata.Handle, AssetStatus::Loading);

        // Load asset using importer
        Ref<Asset> asset;
        if (!AssetImporter::TryLoadData(metadata, asset))
        {
            OLO_CORE_ERROR("Failed to load asset: {}", metadata.FilePath.string());
            SetAssetStatus(metadata.Handle, AssetStatus::Failed);
            return AssetManager::GetPlaceholderAsset(metadata.Type);
        }

        // Successfully loaded
        SetAssetStatus(metadata.Handle, AssetStatus::Loaded);

        // Cache the loaded asset
        {
            TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
            m_LoadedAssets[metadata.Handle] = asset;
        }

        OLO_CORE_TRACE("Loaded asset: {}", metadata.FilePath.string());
        return asset;
    }

#if OLO_ASYNC_ASSETS
    void EditorAssetManager::FileWatcherThreadFunction()
    {
        OLO_CORE_INFO("File watcher thread started");

        while (!m_ShouldTerminate)
        {
            try
            {
                // Perform periodic modification time scan over registry entries
                std::vector<AssetHandle> modifiedAssets;

                {
                    TSharedLock<FSharedMutex> registryLock(m_RegistryMutex);
                    auto allAssets = m_AssetRegistry.GetAllAssets();
                    for (const auto& metadata : allAssets)
                    {
                        if (!metadata.IsValid())
                            continue;

                        // Convert relative path back to absolute for filesystem operations, handling already-absolute paths
                        std::filesystem::path absolutePath = metadata.FilePath.is_absolute() ? metadata.FilePath : (m_ProjectPath / metadata.FilePath);

                        // Use error_code overloads to avoid exceptions that could terminate the background thread
                        std::error_code ec;
                        if (std::filesystem::exists(absolutePath, ec) && !ec)
                        {
                            auto currentWriteTime = std::filesystem::last_write_time(absolutePath, ec);
                            if (!ec && currentWriteTime > metadata.LastWriteTime)
                            {
                                modifiedAssets.push_back(metadata.Handle);
                            }
                            else if (ec)
                            {
                                OLO_CORE_WARN("Failed to get last write time for asset {}: {}", absolutePath.string(), ec.message());
                            }
                            else
                            {
                                // No additional handling required.
                            }
                        }
                        else if (ec)
                        {
                            OLO_CORE_WARN("Error checking asset file existence for {}: {}", absolutePath.string(), ec.message());
                        }
                        else
                        {
                            // No additional handling required.
                        }
                    }
                }

                // Reload modified assets (outside of registry lock to avoid deadlock)
                for (AssetHandle handle : modifiedAssets)
                {
                    OLO_CORE_INFO("Detected file modification, reloading asset: {}", (u64)handle);
                    ReloadDataAsync(handle);
                }
            }
            catch (const std::exception& e)
            {
                OLO_CORE_ERROR("Error in file watcher thread: {}", e.what());
            }

            // Sleep for 1 second between scans
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }

        OLO_CORE_INFO("File watcher thread stopped");
    }
#endif

    std::filesystem::path EditorAssetManager::MakeRegistryKey(const std::filesystem::path& filepath,
                                                              const std::filesystem::path& projectPath)
    {
        // If the project path is empty, return the filepath as-is
        if (projectPath.empty())
            return filepath;

        // Use weakly_canonical for robust path resolution with symlinks and ".." components.
        // The error_code overloads: a canonicalisation failure (a path on a
        // disconnected network share, a permission error mid-walk) must degrade to
        // the input rather than throw out of an import.
        std::error_code ec;
        std::filesystem::path canonicalFile = std::filesystem::weakly_canonical(filepath, ec);
        if (ec || canonicalFile.empty())
            canonicalFile = filepath;
        ec.clear();
        std::filesystem::path canonicalProject = std::filesystem::weakly_canonical(projectPath, ec);
        if (ec || canonicalProject.empty())
            canonicalProject = projectPath;

        // Relative path from the project root — when one exists at all.
        //
        // std::filesystem::relative returns an EMPTY path when no relative path
        // does exist, which on Windows means the two are on different drives:
        // a project on D: and a texture on C: have no common root, so there is
        // nothing to be relative to. That empty key was issue #1098, and every
        // symptom of it is silent:
        //   - the registry key is "", so GetHandleFromPath never matches and a
        //     FRESH handle is minted on every import of the same file;
        //   - every consumer spells the read `m_ProjectPath / metadata.FilePath`,
        //     and `dir / ""` is the DIRECTORY, so the loader is handed a folder
        //     to read pixels from and substitutes a placeholder texture whose
        //     GetPath() is empty;
        //   - SceneSerializer then round-trips that empty path into the scene,
        //     and the next load drops the reference entirely.
        // Keeping the absolute path is correct at every one of those consumers,
        // because `dir / absolute` yields the absolute path unchanged — and
        // three call sites in this file already branch on
        // `metadata.FilePath.is_absolute()`, so an absolute key is a shape the
        // registry was already written to carry.
        ec.clear();
        std::filesystem::path relativePath = std::filesystem::relative(canonicalFile, canonicalProject, ec);
        if (!ec && !relativePath.empty())
            return relativePath;

        // Say so: an asset that cannot be named relative to the project is not
        // portable — moving or packing the project will not bring it along — and
        // that is worth a line in the log even though the load itself now succeeds.
        //
        // Once per file, not once per call. This is not only reached from import:
        // GetAssetHandleFromFilePath routes every ABSOLUTE-path lookup through here,
        // and that is called from the script glue and the imported-material codec,
        // so a cross-drive asset queried in a script would otherwise print on every
        // frame. Same warned-set idiom as the missing-file report below.
        //
        // The dedupe is on the LOG only; the return value stays a pure function of
        // the two inputs, which is what the unit tests pin.
        static FMutex s_CrossDriveWarnMutex;
        static std::unordered_set<std::string> s_CrossDriveWarned;
        bool firstWarn = false;
        {
            TUniqueLock<FMutex> lock(s_CrossDriveWarnMutex);
            firstWarn = s_CrossDriveWarned.insert(canonicalFile.string()).second;
        }
        if (firstWarn)
        {
            OLO_CORE_WARN("EditorAssetManager: '{}' has no path relative to the project root '{}' "
                          "(a different drive, on Windows). Registering it under its ABSOLUTE path, "
                          "which is machine-specific: move the file inside the project to make it "
                          "portable. Reported once per file.",
                          canonicalFile.string(), canonicalProject.string());
        }
        return canonicalFile;
    }

    std::filesystem::path EditorAssetManager::GetRelativePath(const std::filesystem::path& filepath) const
    {
        return MakeRegistryKey(filepath, m_ProjectPath);
    }

    AssetHandle EditorAssetManager::GetAssetHandleFromFilePath(const std::filesystem::path& filepath)
    {
        // Asset registry stores relative paths; normalise the query first
        // so callers can pass either absolute or relative paths.
        const auto relative = filepath.is_absolute() ? GetRelativePath(filepath) : filepath;
        return m_AssetRegistry.GetHandleFromPath(relative);
    }

    std::filesystem::path EditorAssetManager::GetFileSystemPath(AssetHandle handle)
    {
        return GetFileSystemPath(m_AssetRegistry.GetMetadata(handle));
    }

    std::filesystem::path EditorAssetManager::GetFileSystemPath(const AssetMetadata& metadata) const
    {
        if (metadata.FilePath.is_absolute())
            return metadata.FilePath;
        return m_ProjectPath / metadata.FilePath;
    }

    std::string EditorAssetManager::GetFileSystemPathString(const AssetMetadata& metadata)
    {
        return GetFileSystemPath(metadata).string();
    }

    std::unordered_map<AssetHandle, Ref<Asset>> EditorAssetManager::GetLoadedAssets() const
    {
        TSharedLock<FSharedMutex> lock(m_AssetsMutex);
        return m_LoadedAssets;
    }

    void EditorAssetManager::ForEachLoadedAsset(const std::function<bool(AssetHandle, const Ref<Asset>&)>& callback) const
    {
        TSharedLock<FSharedMutex> lock(m_AssetsMutex);
        for (const auto& [handle, asset] : m_LoadedAssets)
        {
            if (!callback(handle, asset))
                break;
        }
    }

#if OLO_ASYNC_ASSETS
    static bool IsInsideMsBuildOutput(const std::filesystem::path& file, const std::filesystem::path& projectRoot);

    void EditorAssetManager::OnFileSystemEvent(const std::string& file, const filewatch::Event change_type)
    {
        // Convert to filesystem path for easier manipulation
        std::filesystem::path filePath(file);
        const auto pathsEqual = [](std::string_view lhs, std::string_view rhs)
        {
#ifdef _WIN32
            return std::ranges::equal(lhs, rhs, [](unsigned char a, unsigned char b)
                                      { return std::tolower(a) == std::tolower(b); });
#else
            return lhs == rhs;
#endif
        };
        const auto watchedHandle = [this, pathsEqual](const std::filesystem::path& path) -> AssetHandle
        {
            if (const auto exact = GetAssetHandleFromFilePath(path); exact != 0)
                return exact;
            const auto key = path.generic_string();
            TSharedLock<FSharedMutex> lock(m_RegistryMutex);
            for (const auto& metadata : m_AssetRegistry.GetAllAssets())
                if (metadata.IsValid() && pathsEqual(key, metadata.FilePath.generic_string()))
                    return metadata.Handle;
            return 0;
        };

        // Accept events that mean "this file now exists / changed at this path":
        // added (new file), modified (edited), and renamed_new (the common
        // write-temp-then-rename save pattern). removed / renamed_old are drops —
        // we neither reload nor import those. Handling added/renamed_new (not just
        // modified) is what lets brand-new files be auto-imported: a freshly
        // copied or moved-in file usually surfaces first as `added`.
        const bool isPresenceEvent = (change_type == filewatch::Event::added) ||
                                     (change_type == filewatch::Event::modified) ||
                                     (change_type == filewatch::Event::renamed_new);

        // .oloitem files are typed gameplay definitions rather than Asset
        // instances, but they still participate in the editor's project
        // watcher. Rebuild the small registry for adds, edits, renames, and
        // removals so the next shot sees the new tuning without restarting.
        if (filePath.extension() == ".oloitem")
        {
            const auto itemsDirectory = Project::GetAssetFileSystemPath("Items");
            if (std::filesystem::exists(itemsDirectory))
            {
                ItemDatabase::LoadFromDirectory(itemsDirectory.string());
            }
            else
            {
                ItemDatabase::Clear();
            }
            return;
        }
        if (pathsEqual(filePath.extension().string(), TextureImport::kSidecarExtension))
        {
            auto sourcePath = filePath;
            sourcePath.replace_extension();
            // Filewatch dispatches this callback on the game thread. Retire
            // cached settings also on removal and rename-away.
            const auto handle = watchedHandle(sourcePath);
            decltype(m_SceneTextures)::node_type retired;
            {
                TUniqueLock<FSharedMutex> lock(m_AssetsMutex);
                retired = m_SceneTextures.extract(handle);
            }
            return;
        }
        if (!isPresenceEvent)
            return;
        if (IsInsideMsBuildOutput(m_ProjectPath / filePath, m_ProjectPath))
            return;

        // Filter by asset extensions to avoid processing non-asset files
        auto extension = filePath.extension();
        if (extension.empty())
            return;

        // Localization files don't go through the AssetManager / serializer
        // path — they're configuration owned by LocalizationManager. We still
        // route them through the existing filewatch so editors and games
        // hot-pick up translation edits without restarting. The reload bumps
        // LocalizationManager::GetGeneration(), which the per-scene
        // LocalizationSystem and the LocalizationPanel both poll.
        if (extension == ".ololocale")
        {
            if (const auto absolutePath = m_ProjectPath / filePath; LocalizationManager::LoadLocale(absolutePath))
            {
                OLO_CORE_INFO("🌐 Hot-reloaded locale '{}'", absolutePath.filename().string());
            }
            return;
        }

        auto assetType = AssetExtensions::GetAssetTypeFromExtension(extension.string());
        if (assetType == AssetType::None)
        {
            OLO_CORE_TRACE("Ignoring file change for non-asset file: {}", filePath.string());
            return;
        }

        OLO_CORE_TRACE("File system event: {} - {} (AssetType: {})", file, (int)change_type, (int)assetType);

        try
        {
            const auto pathStr = filePath.generic_string();
            const auto assetHandle = watchedHandle(filePath);
            const bool alreadyTracked = (assetHandle != 0);

            // Resolve the absolute path once for the existence check and import.
            const std::filesystem::path absolutePath =
                filePath.is_absolute() ? filePath : (m_ProjectPath / filePath);

            // Gather the pure decision inputs (see AssetFileWatchPolicy.h).
            // Existence is a single stat; loaded-status is a cheap shared lock.
            FileWatchDecisionInput decision;
            decision.IsPresenceEvent = true; // already filtered above
            decision.Type = assetType;
            decision.AlreadyTracked = alreadyTracked;
            decision.CurrentlyLoaded = alreadyTracked && IsAssetLoaded(assetHandle);
            if (alreadyTracked && !decision.CurrentlyLoaded && assetType == AssetType::Texture2D)
            {
                TSharedLock<FSharedMutex> lock(m_AssetsMutex);
                if (const auto it = m_LiveSceneTextures.find(assetHandle); it != m_LiveSceneTextures.end())
                    decision.CurrentlyLoaded = std::ranges::any_of(it->second, [](const auto& entry)
                                                                   { return entry.IsValid(); });
            }
            {
                std::error_code statEc;
                decision.ExistsAsRegularFile = std::filesystem::is_regular_file(absolutePath, statEc) && !statEc;
            }

            // A curves-only Alembic archive is a groom source, not an asset
            // (GetRegistrationType): one appearing is not auto-imported, and a
            // tracked one re-exported as curves only stops being a MeshSource.
            if (decision.ExistsAsRegularFile && GetRegistrationType(absolutePath) == AssetType::None)
            {
                if (alreadyTracked)
                {
                    RemoveAsset(assetHandle);
                    m_RegistryFlushPending.store(true, std::memory_order_relaxed);
                    OLO_CORE_INFO("Unregistered {}: it now holds only curves, so it is a groom source, not a MeshSource",
                                  filePath.generic_string());
                }
                else
                {
                    OLO_CORE_TRACE("File change ignored: {} holds only curves (a groom source)", filePath.generic_string());
                }
                return;
            }

            switch (DecideFileWatchAction(decision))
            {
                case FileWatchAction::Reload:
                    OLO_CORE_INFO("🔄 Hot-reload triggered for asset: {} (Handle: {}, Type: {})",
                                  pathStr, (u64)assetHandle, (int)assetType);
                    ReloadDataAsync(assetHandle);
                    break;

                case FileWatchAction::Import:
                    AutoImportNewAsset(absolutePath, assetType);
                    break;

                case FileWatchAction::Ignore:
                    OLO_CORE_TRACE("File change ignored: {} (tracked={}, loaded={}, exists={}, type={})",
                                   pathStr, alreadyTracked, decision.CurrentlyLoaded,
                                   decision.ExistsAsRegularFile, (int)assetType);
                    break;
            }
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("Error handling file system event for {}: {}", file, e.what());
        }
    }

    void EditorAssetManager::AutoImportNewAsset(const std::filesystem::path& absolutePath, AssetType assetType)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::AutoImportNewAsset");

        // ImportAsset is idempotent (returns the existing handle if the path is
        // already registered) and writes *metadata only* — it does not read the
        // file's contents, so registering a file that is still being flushed to
        // disk is safe; the bytes are parsed lazily on first GetAsset. A burst of
        // create/modify events for one new file therefore imports exactly once;
        // later events fall through to the (loaded-only) reload branch.
        if (AssetRegistry::IsInFlightCookFile(absolutePath))
            return; // a cook's temporary; the renamed file arrives as its own event
        const AssetHandle handle = ImportAsset(absolutePath);
        if (handle == 0)
        {
            OLO_CORE_WARN("Auto-import failed for new file: {}", absolutePath.string());
            return;
        }

        OLO_CORE_INFO("✨ Auto-imported new asset: {} (Handle: {}, Type: {})",
                      absolutePath.string(), (u64)handle, (int)assetType);

        // Mark the registry dirty rather than writing it here: dropping a folder
        // of N files fires N separate game-thread import tasks, and a per-file
        // SerializeAssetRegistry() would rewrite the whole registry N times. The
        // single per-frame flush in SyncWithAssetThread() coalesces the burst
        // into one write. (AssetRegistry.oar's extension maps to no AssetType, so
        // writing it can't re-enter this handler — no import loop.) The handle is
        // already live in the in-memory registry; only the disk write is deferred
        // (by at most a frame), and Shutdown() serializes unconditionally.
        m_RegistryFlushPending.store(true, std::memory_order_relaxed);

        // Surface it: notify the editor (Content Browser) that a new asset
        // appeared so it refreshes without a manual import. We are already on the
        // game thread (OnFileSystemEvent is dispatched via EnqueueGameThreadTask),
        // so dispatch inline. The event carries the absolute path so listeners can
        // resolve it against their own root without the project base.
        if (Application* app = Application::TryGet())
        {
            AssetImportedEvent evt(handle, assetType, absolutePath);
            app->OnEvent(evt);
        }
    }
#endif

    AssetMetadata EditorAssetManager::GetMetadata(AssetHandle handle) const
    {
        // Return by value to prevent dangling reference after lock is released.
        // Previously returned const reference while holding shared_lock, but the lock
        // was released when the function returned (end of scope), creating a race where:
        // 1. Thread A gets reference to metadata
        // 2. Lock is released when function returns
        // 3. Thread B removes the asset
        // 4. Thread A's reference is now dangling
        TSharedLock<FSharedMutex> lock(m_RegistryMutex);
        return m_AssetRegistry.GetMetadata(handle);
    }

    bool EditorAssetManager::SetMetadata(AssetHandle handle, const AssetMetadata& metadata)
    {
        TUniqueLock<FSharedMutex> lock(m_RegistryMutex);
        // UpdateMetadata only UPDATES: an unknown handle logs a warning and writes
        // nothing. Every caller that mints a handle itself and then calls this to
        // register it -- CreateOrReplaceAsset, the Scene Hierarchy panel's
        // "Save as Prefab", AssetPackBuilder's temporary manager, the prefab
        // automation commands -- therefore left the asset unregistered while
        // appearing to succeed, which shows up much later as an asset that resolves
        // in this session and is gone after a restart. Insert when the handle is
        // new; AddAsset keeps the path mapping in step.
        AssetMetadata stored = metadata;
        stored.Handle = handle;
        return m_AssetRegistry.Exists(handle) ? m_AssetRegistry.UpdateMetadata(handle, stored)
                                              : m_AssetRegistry.AddAsset(stored);
    }

    void EditorAssetManager::SetAssetStatus(AssetHandle handle, AssetStatus status)
    {
        TUniqueLock<FSharedMutex> lock(m_RegistryMutex);
        auto metadata = m_AssetRegistry.GetMetadata(handle);
        if (metadata.IsValid())
        {
            metadata.Status = status;
            m_AssetRegistry.UpdateMetadata(handle, metadata);
        }
    }

    void EditorAssetManager::UnregisterGroomSourceArchives()
    {
        // Only a MeshSource can stop being one: GetRegistrationType reads nothing
        // for any other type, so this opens exactly the registered Alembic archives.
        for (const AssetMetadata& metadata : m_AssetRegistry.GetAssetsOfType(AssetType::MeshSource))
        {
            if (GetRegistrationType(GetFileSystemPath(metadata)) == AssetType::None)
            {
                m_AssetRegistry.RemoveAsset(metadata.Handle);
                OLO_CORE_INFO("Unregistered {} (handle {}): it holds only curves, so it is a groom source, not a "
                              "MeshSource",
                              metadata.FilePath.generic_string(), static_cast<u64>(metadata.Handle));
            }
        }
    }

    // An MSBuild intermediate or output directory: `obj` or `bin` beside a .csproj.
    // `dotnet build` writes generated sources there (AssemblyInfo.cs and friends);
    // they are build products, not project assets, and declare no script class, so
    // registering them made every Build Game log "declares no class" errors.
    static bool IsMsBuildOutputDirectory(const std::filesystem::path& directory)
    {
        const auto name = directory.filename().string();
        const auto equalsIgnoreCase = [&name](std::string_view other)
        {
            return name.size() == other.size() &&
                   std::equal(name.begin(), name.end(), other.begin(), [](unsigned char a, unsigned char b)
                              { return std::tolower(a) == std::tolower(b); });
        };
        if (!equalsIgnoreCase("obj") && !equalsIgnoreCase("bin"))
            return false;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(directory.parent_path(), ec), end; !ec && it != end; it.increment(ec))
        {
            auto extension = it->path().extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c)
                                   { return static_cast<char>(std::tolower(c)); });
            if (extension == ".csproj")
                return true;
        }
        return false;
    }

    // Only directories inside the project count: a `bin` above the project root
    // (C:/work/bin/MyGame) must not hide the whole project from the watcher.
    static bool IsInsideMsBuildOutput(const std::filesystem::path& file, const std::filesystem::path& projectRoot)
    {
        const auto root = projectRoot.lexically_normal();
        for (auto dir = file.lexically_normal().parent_path(); !dir.empty() && dir != dir.parent_path() && dir != root;
             dir = dir.parent_path())
        {
            if (IsMsBuildOutputDirectory(dir))
                return true;
        }
        return false;
    }

    void EditorAssetManager::ScanDirectoryForAssets(const std::filesystem::path& directory)
    {
        OLO_PROFILER_SCOPE("EditorAssetManager::ScanDirectoryForAssets");

        if (!std::filesystem::exists(directory))
        {
            OLO_CORE_WARN("Directory does not exist for asset scanning: {}", directory.string());
            return;
        }

        std::error_code ec;
        auto iterator = std::filesystem::recursive_directory_iterator(directory, ec);
        if (ec)
        {
            OLO_CORE_ERROR("Failed to create recursive directory iterator for {}: {}", directory.string(), ec.message());
            return;
        }

        for (auto it = iterator; it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (ec)
            {
                OLO_CORE_WARN("Error advancing directory iterator during asset scan: {}", ec.message());
                ec.clear(); // Clear error and continue with next iteration
                continue;
            }

            try
            {
                const auto& entry = *it;

                std::error_code dir_ec;
                if (entry.is_directory(dir_ec) && !dir_ec && IsMsBuildOutputDirectory(entry.path()))
                {
                    it.disable_recursion_pending();
                    continue;
                }

                // Check if it's a regular file using error_code overload
                std::error_code file_ec;
                bool isRegularFile = entry.is_regular_file(file_ec);
                if (file_ec)
                {
                    OLO_CORE_WARN("Error checking file type for {}: {}", entry.path().string(), file_ec.message());
                    continue; // Skip this entry and continue
                }

                if (isRegularFile)
                {
                    // Get the path safely
                    std::filesystem::path entryPath;
                    try
                    {
                        entryPath = entry.path();
                    }
                    catch (const std::filesystem::filesystem_error& path_ex)
                    {
                        OLO_CORE_WARN("Error getting path for directory entry: {}", path_ex.what());
                        continue; // Skip this entry and continue
                    }

                    AssetType type = AssetExtensions::GetAssetTypeFromPath(entryPath.string());
                    if (type != AssetType::None)
                    {
                        ImportAsset(entryPath);
                    }
                }
            }
            catch (const std::filesystem::filesystem_error& ex)
            {
                OLO_CORE_WARN("Filesystem error processing directory entry during asset scan: {}", ex.what());
                // Continue to next entry
                continue;
            }
            catch (const std::exception& ex)
            {
                OLO_CORE_WARN("Unexpected error processing directory entry during asset scan: {}", ex.what());
                // Continue to next entry
                continue;
            }
        }
    }

    bool EditorAssetManager::SerializeAssetRegistry()
    {
        try
        {
            // Deliberately takes NO m_RegistryMutex. AssetRegistry::Serialize
            // acquires the registry's own FSharedMutex in shared mode around the
            // whole write, so the snapshot is already consistent; an outer
            // exclusive m_RegistryMutex added nothing but a way to deadlock.
            //
            // It is the *second* acquisition that kills you: m_RegistryMutex is a
            // non-recursive FSharedMutex, so any caller that already holds it and
            // then reaches this function parks the calling thread forever with no
            // assert, no log line and no CPU burn. That happened twice inside one
            // day — issue #439's lightmap re-bake (fixed in aa37548c7 by moving one
            // call outside the lock) and issue #863's filewatch hot-reload during a
            // cold-cache scene load, which is the SAME line reached by a different
            // trigger. Moving individual call sites out of the lock fixes one
            // caller; not locking here at all fixes every present and future one.
            //
            // What m_RegistryMutex is still for: compound read-modify-write
            // sequences on m_AssetRegistry (SetAssetStatus, the status updates in
            // SyncWithAssetThread, ReloadData's LastWriteTime refresh), where two
            // individually-atomic AssetRegistry calls have to be atomic together.
            // A single self-synchronised call like Serialize needs none of that.
            if (m_RegistryPath.empty())
                return false;
            const auto& registryPath = m_RegistryPath;
            if (m_RegistryWritesBlocked.load(std::memory_order_acquire))
            {
                OLO_CORE_ERROR("Not saving the asset registry to {}: the rejected registry there could not be moved "
                               "aside at startup, and saving would overwrite it. Move it away and reopen the project.",
                               registryPath.string());
                return false;
            }
            return m_AssetRegistry.Serialize(registryPath);
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("Failed to serialize asset registry: {}", e.what());
            return false;
        }
    }

} // namespace OloEngine
