#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Asset/AssetTypes.h"
#include "OloEngine/Asset/AssetManager/AssetManagerBase.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Project/Project.h"

#include <functional>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Asynchronous asset loading can be disabled by setting this to 0
// If you do this, then assets will not be automatically reloaded if/when they are changed by some external tool,
// and you will have to manually reload them via content browser panel.
#ifndef OLO_ASYNC_ASSETS
#define OLO_ASYNC_ASSETS 1
#endif

namespace OloEngine
{
    /**
     * @brief Static facade for asset management operations
     *
     * Provides a unified static API that abstracts the dual-manager system
     * (EditorAssetManager vs RuntimeAssetManager). All operations are forwarded
     * to the appropriate manager based on the current project configuration.
     *
     * This class serves as the primary interface for all asset operations
     * throughout the engine, providing type-safe template methods and
     * convenient static access patterns.
     */
    class AssetManager
    {
      public:
        /**
         * @brief Check if an asset handle could potentially be valid
         * @param assetHandle Handle to validate
         * @return True if the handle could be valid (says nothing about the asset itself)
         */
        static bool IsAssetHandleValid(AssetHandle assetHandle)
        {
            return GetActiveManager()->IsAssetHandleValid(assetHandle);
        }

        /**
         * @brief Check if an asset is valid and can be used
         * @param assetHandle Handle of the asset to check
         * @return True if the asset is valid (will attempt to load if not already loaded)
         *
         * An asset is invalid if any of the following are true:
         * - The asset handle is invalid
         * - The file referred to by asset metadata is missing
         * - The asset could not be loaded from file
         */
        static bool IsAssetValid(AssetHandle assetHandle)
        {
            return GetActiveManager()->IsAssetValid(assetHandle);
        }

        /**
         * @brief Check if an asset file is missing
         * @param assetHandle Handle of the asset to check
         * @return True if the asset file is missing
         *
         * Note: This checks for file existence but doesn't attempt to load the asset.
         * Memory-only assets cannot be missing.
         */
        static bool IsAssetMissing(AssetHandle assetHandle)
        {
            return GetActiveManager()->IsAssetMissing(assetHandle);
        }

        /**
         * @brief Check if an asset exists only in memory
         * @param handle Handle of the asset
         * @return True if asset has no backing file
         */
        static bool IsMemoryAsset(AssetHandle handle)
        {
            return GetActiveManager()->IsMemoryAsset(handle);
        }

        /**
         * @brief Check whether a file-backed asset is loaded (resident) right now
         * @param handle Handle of the asset
         * @return True if GetAsset would return it without loading. A memory-only
         *         asset is always resident; ask IsMemoryAsset for that.
         */
        static bool IsAssetLoaded(AssetHandle handle)
        {
            return GetActiveManager()->IsAssetLoaded(handle);
        }

        /**
         * @brief Check if an asset has a backing file
         * @param handle Handle of the asset
         * @return True if asset has a physical file
         */
        static bool IsPhysicalAsset(AssetHandle handle)
        {
            return GetActiveManager()->IsPhysicalAsset(handle);
        }

        /**
         * @brief Reload asset data from file synchronously
         * @param assetHandle Handle of the asset to reload
         * @return True if reload was successful
         */
        static bool ReloadData(AssetHandle assetHandle)
        {
            return GetActiveManager()->ReloadData(assetHandle);
        }

        /**
         * @brief Ensure a specific asset is current (reload if modified)
         * @param assetHandle Handle of the asset to check
         * @return True if asset is current or was successfully updated
         */
        static bool EnsureCurrent(AssetHandle assetHandle)
        {
            return GetActiveManager()->EnsureCurrent(assetHandle);
        }

        /**
         * @brief Ensure all loaded assets are current
         * @return True if all assets are current or were successfully updated
         */
        static bool EnsureAllLoadedCurrent()
        {
            return GetActiveManager()->EnsureAllLoadedCurrent();
        }

        /**
         * @brief Get the type of an asset
         * @param assetHandle Handle of the asset
         * @return AssetType of the asset
         */
        static AssetType GetAssetType(AssetHandle assetHandle)
        {
            return GetActiveManager()->GetAssetType(assetHandle);
        }

        /**
         * @brief Get asset metadata by handle
         * @param assetHandle Handle of the asset
         * @return Copy of AssetMetadata for the asset, or empty metadata if not found
         *
         * Returns by value for thread-safety since underlying managers may return copies.
         */
        static AssetMetadata GetAssetMetadata(AssetHandle assetHandle)
        {
            return GetActiveManager()->GetAssetMetadata(assetHandle);
        }

        /**
         * @brief Synchronize with the asset loading thread
         *
         * Ensures any pending async operations are completed or processed
         */
        static void SyncWithAssetThread()
        {
#if OLO_ASYNC_ASSETS
            GetActiveManager()->SyncWithAssetThread();
#endif
        }

        /**
         * @brief Get a placeholder asset for a specific type
         * @param type Asset type to get placeholder for
         * @return Reference to placeholder asset
         */
        static Ref<Asset> GetPlaceholderAsset(AssetType type);

        /**
         * @brief Get an asset synchronously with type safety
         * @tparam T Asset type to retrieve
         * @param assetHandle Handle of the asset
         * @return Typed reference to the asset; a visible placeholder for a
         *         dangling/unresolvable reference; nullptr for an empty (0) handle
         *
         * Robustness contract (issue #455): a broken/moved/deleted reference must not
         * fail silently with null (which downstream code dereferences and crashes).
         * - A zero handle is a legitimate unset slot and stays null.
         * - A non-zero handle that resolves to nothing, or to a placeholder a manager
         *   substituted on load (missing file / corrupt payload), yields the matching
         *   PlaceholderAsset unwrapped to T (e.g. a magenta texture / cube mesh) and a
         *   one-time warning, so the frame shows a stand-in instead of null/crash.
         */
        template<typename T>
        static Ref<T> GetAsset(AssetHandle assetHandle)
        {
            static_assert(std::is_base_of<Asset, T>::value,
                          "GetAsset only works for types derived from Asset");

            Ref<Asset> asset = GetActiveManager()->GetAsset(assetHandle);
            if (asset)
            {
                if (Ref<T> castedAsset = asset.As<T>())
                    return castedAsset;
            }
            else if (assetHandle == 0)
            {
                // A zero handle is a legitimate unset slot, not a dangling reference.
                return nullptr;
            }

            // Either the handle resolved to a placeholder / wrong-type asset, or it is a
            // dangling non-zero reference. ResolveAssetOrPlaceholder() unwraps a
            // placeholder to a visible stand-in, substitutes one for a dangling handle
            // (warning once), or surfaces a genuine wrong-type cast warning.
            //
            // Bind to a concrete Ref<Asset> first: a T::GetStaticType() argument makes the
            // call expression type-dependent, so calling .As<T>() directly on it would need
            // the `template` keyword under Clang (MSVC is lenient). The local sidesteps that.
            Ref<Asset> resolved = ResolveAssetOrPlaceholder(assetHandle, asset, T::GetStaticType());
            return resolved.As<T>();
        }

        /**
         * @brief Get an asset asynchronously with type safety
         * @tparam T Asset type to retrieve
         * @param assetHandle Handle of the asset
         * @return AsyncAssetResult containing the typed asset and ready state
         */
        template<typename T>
        static AsyncAssetResult<T> GetAssetAsync(AssetHandle assetHandle)
        {
#if OLO_ASYNC_ASSETS
            AsyncAssetResult<Asset> result = GetActiveManager()->GetAssetAsync(assetHandle);
            return AsyncAssetResult<T>(result);
#else
            return { GetAsset<T>(assetHandle), true };
#endif
        }

        /**
         * @brief Get all assets of a specific type
         * @tparam T Asset type to search for
         * @return Set of asset handles of the specified type
         */
        template<typename T>
        static std::unordered_set<AssetHandle> GetAllAssetsWithType()
        {
            static_assert(std::is_base_of<Asset, T>::value,
                          "GetAllAssetsWithType only works for types derived from Asset");

            return GetActiveManager()->GetAllAssetsWithType(T::GetStaticType());
        }

        /**
         * @brief Get all currently loaded assets
         * @return Map of asset handles to asset references
         */
        static std::unordered_map<AssetHandle, Ref<Asset>> GetLoadedAssets()
        {
            return GetActiveManager()->GetLoadedAssets();
        }

        /**
         * @brief Add a memory-only asset to the manager
         * @tparam TAsset Asset type (must derive from Asset)
         * @param asset Asset to add
         * @return Handle of the added asset
         *
         * Note: The memory-only asset must be fully initialized before calling this function.
         * Assets are not thread-safe themselves but can be accessed from multiple threads.
         * Thread safety depends on assets being immutable once added to the asset manager.
         */
        template<typename TAsset>
        static AssetHandle AddMemoryOnlyAsset(Ref<TAsset> asset)
        {
            static_assert(std::is_base_of<Asset, TAsset>::value,
                          "AddMemoryOnlyAsset only works for types derived from Asset");

            if (!asset)
            {
                OLO_CORE_ERROR("AssetManager::AddMemoryOnlyAsset - Attempted to add null asset");
                return AssetHandle{};
            }

            if (!asset->m_Handle)
            {
                asset->SetHandle(AssetHandle()); // Generate new handle using protected setter
            }

            GetActiveManager()->AddMemoryOnlyAsset(asset);
            return asset->m_Handle;
        }

        /**
         * @brief Get memory-only asset if it exists
         * @param handle Handle of the memory asset
         * @return Asset reference if exists in memory only, nullptr otherwise
         */
        static Ref<Asset> GetMemoryAsset(AssetHandle handle)
        {
            return GetActiveManager()->GetMemoryAsset(handle);
        }

        /**
         * @brief Register that an asset depends on another asset
         * @param handle Handle of the dependent asset
         * @param dependency Handle of the dependency asset
         *
         * Example: A material (handle) depends on a texture (dependency)
         */
        static void RegisterDependency(AssetHandle handle, AssetHandle dependency)
        {
            GetActiveManager()->RegisterDependency(handle, dependency);
        }

        /**
         * @brief Remove a specific dependency relationship
         * @param handle Handle of the dependent asset
         * @param dependency Handle of the dependency asset
         */
        static void DeregisterDependency(AssetHandle handle, AssetHandle dependency)
        {
            GetActiveManager()->DeregisterDependency(handle, dependency);
        }

        /**
         * @brief Remove all dependencies of an asset
         * @param handle Handle of the asset to clear dependencies for
         */
        static void DeregisterDependencies(AssetHandle handle)
        {
            GetActiveManager()->DeregisterDependencies(handle);
        }

        /**
         * @brief Remove an asset from the manager
         * @param handle Handle of the asset to remove
         */
        static void RemoveAsset(AssetHandle handle)
        {
            GetActiveManager()->RemoveAsset(handle);
        }

        /**
         * @brief Get the reload generation counter for an asset
         * @param handle Handle of the asset
         * @return Current generation count (0 = never reloaded)
         */
        static u32 GetAssetGeneration(AssetHandle handle)
        {
            return GetActiveManager()->GetAssetGeneration(handle);
        }

      private:
        static Ref<AssetManagerBase> GetActiveManager()
        {
            auto manager = Project::GetAssetManager();
            OLO_CORE_ASSERT(manager, "Asset manager not initialized");
            return manager;
        }

        /**
         * @brief Return the inner usable asset wrapped by a PlaceholderAsset
         * @param asset Candidate asset (may be a placeholder wrapper or anything else)
         * @return The wrapped Texture2D/MaterialAsset/Mesh as Ref<Asset>, or nullptr
         *
         * Placeholders wrap a real renderable (PlaceholderTexture -> Texture2D, ...);
         * this unwraps that inner asset so GetAsset<T>() can hand back a usable T.
         * Returns nullptr for non-placeholders and for placeholders with no inner
         * asset (generic / audio). Defined in the .cpp to keep the heavy
         * placeholder/renderer includes out of this widely-included header.
         */
        static Ref<Asset> UnwrapPlaceholder(const Ref<Asset>& asset);

        /**
         * @brief Resolve a non-direct-cast GetAsset<T>() outcome to a usable asset
         * @param assetHandle The requested handle (used to warn once per dangling handle)
         * @param resolved What the active manager returned (null, a placeholder, or a wrong-type asset)
         * @param type The statically-requested asset type
         * @return An asset to cast to T: an unwrapped placeholder, a freshly substituted
         *         placeholder for a dangling handle, or nullptr
         *
         * Centralises the placeholder-fallback policy so the template stays thin and the
         * heavy placeholder/renderer includes stay in the .cpp:
         * - @p resolved is a placeholder a manager substituted on load -> unwrap to a
         *   visible inner asset (nullptr for generic placeholders; no log spam).
         * - @p resolved is a genuine wrong-type asset -> warn about the cast, return null.
         * - @p resolved is null and @p assetHandle is non-zero -> dangling reference:
         *   substitute the type-correct placeholder and warn once.
         */
        static Ref<Asset> ResolveAssetOrPlaceholder(AssetHandle assetHandle, const Ref<Asset>& resolved, AssetType type);
    };

} // namespace OloEngine
