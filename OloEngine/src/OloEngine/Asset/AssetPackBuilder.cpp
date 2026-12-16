#include "OloEnginePCH.h"

#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Renderer/BC6HGpuEncoder.h"
#include "OloEngine/Asset/AssetImporter.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/MaterialAsset.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Prefab.h"
#include "OloEngine/UI/UITheme.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ImportedMaterialCodec.h"
#include "OloEngine/Serialization/AssetPackFile.h"
#include "OloEngine/Serialization/FileStream.h"
#include "OloEngine/Task/GameThreadCall.h"

#include <algorithm>
#include <optional>
#include <functional>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <format>
#include <fstream>
#include <filesystem>
#include <mutex>
#include <stdexcept>

namespace OloEngine
{
    namespace
    {
        // Asset handles repeat across projects and processes. Claim a directory
        // exclusively for this build and retain it until all staged data is read.
        class PackScratchDirectory
        {
          public:
            PackScratchDirectory()
            {
                const auto root = std::filesystem::temp_directory_path();
                for (u32 attempt = 0; attempt < 64; ++attempt)
                {
                    const auto candidate = root / ("OloAssetPack-" + std::to_string(static_cast<u64>(UUID{})));
                    if (std::filesystem::create_directory(candidate))
                    {
                        m_Path = candidate;
                        return;
                    }
                }
                throw std::runtime_error("Could not claim an asset-pack scratch directory");
            }

            ~PackScratchDirectory()
            {
                std::error_code ec;
                std::filesystem::remove_all(m_Path, ec);
            }

            PackScratchDirectory(const PackScratchDirectory&) = delete;
            PackScratchDirectory& operator=(const PackScratchDirectory&) = delete;

            const std::filesystem::path& GetPath() const
            {
                return m_Path;
            }

          private:
            std::filesystem::path m_Path;
        };

        // `step(i)` for every i in [0, count), ON THE GAME THREAD, a frame's
        // worth at a time. An asset load creates GPU resources, which belong to
        // the game thread (Tasks::RunOnGameThreadAndWait). One call per asset
        // made a build load one asset per frame; one call for all of them would
        // freeze the editor for the whole load. Each call loads for up to
        // kGameThreadBatch, then hands back; `afterBatch(begin, end)` runs on
        // this worker between calls. False when the build was cancelled.
        constexpr auto kGameThreadBatch = std::chrono::milliseconds(8);

        [[nodiscard]] bool ForEachOnGameThread(sizet count, const std::atomic<bool>* cancelToken, const char* name,
                                               const std::function<void(sizet)>& step,
                                               const std::function<void(sizet, sizet)>& afterBatch = {})
        {
            sizet next = 0;
            while (next < count)
            {
                if (cancelToken && cancelToken->load(std::memory_order_acquire))
                {
                    return false;
                }
                const sizet begin = next;
                const std::optional<sizet> end = Tasks::RunOnGameThreadAndWait<sizet>(
                    [&step, begin, count]()
                    {
                        const auto start = std::chrono::steady_clock::now();
                        sizet i = begin;
                        do
                        {
                            step(i);
                            ++i;
                        } while (i < count && std::chrono::steady_clock::now() - start < kGameThreadBatch);
                        return i;
                    },
                    cancelToken, name);
                if (!end.has_value())
                {
                    return false;
                }
                if (afterBatch)
                {
                    afterBatch(begin, *end);
                }
                next = *end;
            }
            return true;
        }

        // Every cache artefact under the active project's asset directory, as the pack cook would
        // register it; empty with no project, nullopt when the walk could not finish.
        [[nodiscard]] std::optional<std::vector<AssetMetadata>> CacheArtefactsOnDisk()
        {
            if (!Project::GetActive())
                return std::vector<AssetMetadata>{};
            AssetRegistry onDisk;
            if (!EditorAssetManager::RegisterCacheArtefacts(onDisk, Project::GetAssetDirectory(), Project::GetProjectDirectory()))
                return std::nullopt;
            return onDisk.GetAllAssets();
        }
    } // namespace

    AssetPackBuilder::BuildResult AssetPackBuilder::BuildFromActiveProject(const BuildSettings& settings, std::atomic<f32>& progress, const std::atomic<bool>* cancelToken)
    {
        OLO_PROFILE_FUNCTION();

        if (auto project = Project::GetActive(); !project)
        {
            OLO_CORE_ERROR("AssetPackBuilder::BuildFromActiveProject - No active project");
            return { false, "No active project loaded", 0, 0, {} };
        }

        // Load the asset registry from disk so we pack ALL registered assets,
        // not just the ones currently cached in memory (GetLoadedAssets).
        auto registryPath = Project::GetAssetRegistryPath();
        if (!std::filesystem::exists(registryPath))
        {
            OLO_CORE_ERROR("AssetPackBuilder::BuildFromActiveProject - Asset registry not found: {}", registryPath.string());
            return { false, "Asset registry file not found: " + registryPath.string(), 0, 0, {} };
        }

        // A registry this build cannot read (another format version, a truncated file) must stop
        // the build: packing the empty registry it leaves behind ships a game with no assets.
        AssetRegistry registry;
        if (!registry.Deserialize(registryPath))
        {
            OLO_CORE_ERROR("AssetPackBuilder::BuildFromActiveProject - Asset registry could not be read: {}", registryPath.string());
            return { false, "Asset registry could not be read (see the log): " + registryPath.string(), 0, 0, {} };
        }

        // Cache artefacts (the cooked embedded textures under Assets/cache/) are never in the
        // registry file (#1664). The meshes that use them reference them by their derived
        // handle, so add them from disk under that handle, or the pack ships those meshes mapless.
        const std::optional<sizet> cacheArtefacts =
            EditorAssetManager::RegisterCacheArtefacts(registry, Project::GetAssetDirectory(), Project::GetProjectDirectory());
        if (!cacheArtefacts)
        {
            // A part-way walk leaves later artefacts out of the registry; the pack would ship
            // without them and still report success.
            return { false, "Could not list the cache artefacts under " + Project::GetAssetDirectory().string() + " (see the log); the pack would miss cooked textures", 0, 0, {} };
        }
        OLO_CORE_INFO("AssetPackBuilder: registered {} cache artefact(s) from {}", *cacheArtefacts,
                      Project::GetAssetDirectory().string());

        OLO_CORE_INFO("AssetPackBuilder: Starting asset pack build from active project ({} registered assets)", registry.GetAllAssets().size());
        // The walk above is the baseline: every cache artefact it saw is in the registry, so any
        // other found after the loads was cooked since, by the loads or by an editor session
        // running beside the build. A second walk taken here would hide the latter.
        return BuildFromRegistryWithCacheBaseline(registry, settings, progress, cancelToken, {});
    }

    AssetPackBuilder::BuildResult AssetPackBuilder::BuildFromRegistry(const AssetRegistry& assetRegistry, const BuildSettings& settings, std::atomic<f32>& progress, const std::atomic<bool>* cancelToken)
    {
        // The cache artefacts on disk now are the caller's to list: a caller packing a subset of
        // the project must not receive every cooked texture of it.
        const std::optional<std::vector<AssetMetadata>> cachedBefore = CacheArtefactsOnDisk();
        if (!cachedBefore)
            return { false, "Could not list the cache artefacts under the asset directory (see the error above)", 0, 0, {} };
        return BuildFromRegistryWithCacheBaseline(assetRegistry, settings, progress, cancelToken, *cachedBefore);
    }

    AssetPackBuilder::BuildResult AssetPackBuilder::BuildFromRegistryWithCacheBaseline(const AssetRegistry& assetRegistry,
                                                                                       const BuildSettings& settings,
                                                                                       std::atomic<f32>& progress,
                                                                                       const std::atomic<bool>* cancelToken,
                                                                                       const std::vector<AssetMetadata>& cacheBaseline)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_INFO("AssetPackBuilder: Starting asset pack build from provided registry");

        BuildResult result;
        result.m_OutputPath = settings.m_OutputPath;

        try
        {
            // Check for cancellation before starting
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: Build cancelled before starting");
                return { false, "Build cancelled by user", 0, 0, {} };
            }

            // Create a temporary EditorAssetManager to handle the assets from the registry
            auto tempAssetManager = Ref<EditorAssetManager>::Create();
            // Read the saved handles without letting the temporary manager scan or rewrite
            // the registry that the caller took this snapshot from.
            tempAssetManager->InitializeReadOnly();
            // ...and released on the game thread, on every way out of this
            // scope. Its assets own GPU resources the game thread created (the
            // loads below run there); destroyed on this worker, they queued their
            // Vulkan reclaims while the frame walked that queue, and the editor
            // crashed the moment a build finished.
            struct ReleaseOnGameThread
            {
                Ref<EditorAssetManager>& Manager;
                ~ReleaseOnGameThread()
                {
                    if (Manager)
                    {
                        Tasks::PostToGameThread([manager = std::move(Manager)]() mutable
                                                {
                            manager->Shutdown();
                            manager.Reset(); },
                                                "AssetPackBuilder::ReleaseTempAssets");
                    }
                }
            } releaseTempAssets{ tempAssetManager };

            // Load all assets from the provided registry
            auto allAssets = assetRegistry.GetAllAssets();
            OLO_CORE_INFO("AssetPackBuilder: Loading {} assets from registry", allAssets.size());

            // A mesh load below can cook an embedded texture to Assets/cache/. Model registers
            // the cooked file with the PROJECT's asset manager, not this temporary one, so a
            // texture cooked during this build would be missing from the pack while the packed
            // mesh records its handle (#1664). cacheBaseline tells the files cooked since the
            // build started apart from those that were already there, which are the caller's
            // to list.

            // Set up progress tracking for asset loading
            float loadProgress = 0.0f;
            float progressPerAsset = 0.3f / static_cast<float>(allAssets.size()); // Reserve 30% for loading

            sizet loadedCount = 0;
            sizet failedCount = 0;

            // Load each asset of a batch into the temporary manager, ON THE GAME THREAD
            // (ForEachOnGameThread). A load creates the asset's GPU resources (texture pixels,
            // mesh buffers), and this build runs on a worker: on Vulkan its load-time uploads
            // submitted to the frame's queue from a second thread and lost the device.
            const auto loadBatch = [&](const std::vector<AssetMetadata>& batch, float perAsset) -> bool
            {
                std::vector<Ref<Asset>> loadedAssets(batch.size());
                std::vector<std::string> loadErrors(batch.size());
                const bool completed = ForEachOnGameThread(
                    batch.size(), cancelToken, "AssetPackBuilder::LoadAssets",
                    [&](sizet i)
                    {
                        try
                        {
                            if (!tempAssetManager->SetMetadata(batch[i].Handle, batch[i]))
                            {
                                loadErrors[i] = "the asset registry refused its entry (see the error above)";
                                return;
                            }
                            loadedAssets[i] = tempAssetManager->GetAsset(batch[i].Handle);
                        }
                        catch (const std::exception& e)
                        {
                            loadErrors[i] = e.what();
                        }
                    },
                    [&](sizet begin, sizet end)
                    {
                        for (sizet i = begin; i < end; ++i)
                        {
                            const auto& metadata = batch[i];
                            const Ref<Asset>& asset = loadedAssets[i];
                            if (!loadErrors[i].empty())
                            {
                                ++failedCount;
                                OLO_CORE_ERROR("AssetPackBuilder: Exception loading asset {} ({}): {}", metadata.Handle,
                                               metadata.FilePath.string(), loadErrors[i]);
                            }
                            // A load that fails comes back as the type's PLACEHOLDER,
                            // not null, and is not cached, so it never reaches the
                            // pack. It used to be counted as loaded: a build that
                            // dropped every groom .abc reported "0 failed".
                            else if (asset && PlaceholderAssetManager::IsPlaceholderAsset(asset))
                            {
                                ++failedCount;
                                OLO_CORE_WARN("AssetPackBuilder: asset {} ({}) did not load and is NOT in the pack; the editor "
                                              "draws a placeholder for it",
                                              metadata.Handle, metadata.FilePath.string());
                            }
                            else if (asset)
                            {
                                ++loadedCount;
                                OLO_CORE_TRACE("AssetPackBuilder: Loaded asset {} ({})", metadata.Handle, metadata.FilePath.string());
                            }
                            else
                            {
                                ++failedCount;
                                OLO_CORE_WARN("AssetPackBuilder: Failed to load asset {} ({})", metadata.Handle,
                                              metadata.FilePath.string());
                            }
                            loadProgress += perAsset;
                        }
                        progress = loadProgress;
                    });
                // The results hold references to assets the game thread created;
                // the temporary manager owns them too, and it is released there.
                loadedAssets.clear();
                return completed;
            };

            bool loadsCompleted = loadBatch(allAssets, progressPerAsset);
            if (loadsCompleted)
            {
                const std::optional<std::vector<AssetMetadata>> cachedAfter = CacheArtefactsOnDisk();
                if (!cachedAfter)
                    return { false, "Could not list the cache artefacts the asset loads cooked (see the error above)", 0, 0, {} };
                std::unordered_set<AssetHandle> known;
                for (const auto& metadata : cacheBaseline)
                    known.insert(metadata.Handle);
                for (const auto& metadata : allAssets)
                    known.insert(metadata.Handle);
                std::vector<AssetMetadata> cooked;
                for (const auto& metadata : *cachedAfter)
                {
                    if (!known.contains(metadata.Handle))
                        cooked.push_back(metadata);
                }
                if (!cooked.empty())
                {
                    OLO_CORE_INFO("AssetPackBuilder: the loads cooked {} cache artefact(s); loading them into the pack",
                                  cooked.size());
                    loadsCompleted = loadBatch(cooked, 0.0f);
                }
            }
            if (!loadsCompleted)
            {
                OLO_CORE_INFO("AssetPackBuilder: Build cancelled during asset loading");
                return { false, "Build cancelled by user", 0, 0, {} };
            }

            OLO_CORE_INFO("AssetPackBuilder: Loaded {}/{} assets successfully ({} failed)", loadedCount, loadedCount + failedCount, failedCount);

            // Check if we have any loaded assets to pack
            if (loadedCount == 0)
            {
                return { false, "No assets could be loaded from the registry", 0, 0, settings.m_OutputPath, failedCount };
            }

            // Check for cancellation before starting the build
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: Build cancelled before packing");
                return { false, "Build cancelled by user", 0, 0, {} };
            }

            // The build reports its own 0..1 into the last 70% of the caller's progress
            // directly (#1533): no forwarding task, which ran inline and forever on this
            // thread whenever no task worker was free to take it.
            result = BuildImpl(tempAssetManager, settings, ProgressRange{ progress, 0.3f, 0.7f }, cancelToken);
            result.m_FailedAssetCount = failedCount;

            // Update final progress; a failed build keeps the value it stopped at.
            if (result.m_Success)
                progress = 1.0f;

            return result;
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("AssetPackBuilder::BuildFromRegistry - Exception: {}", e.what());
            return { false, "Exception during build: " + std::string(e.what()), 0, 0, {} };
        }
        catch (...)
        {
            OLO_CORE_ERROR("AssetPackBuilder::BuildFromRegistry - Unknown exception");
            return { false, "Unknown exception during build", 0, 0, {} };
        }
    }

    std::unordered_map<AssetHandle, bool> AssetPackBuilder::CollectTextureColorSpaceIntents(
        const std::unordered_map<AssetHandle, Ref<Asset>>& assets)
    {
        OLO_PROFILE_FUNCTION();

        std::vector<Ref<Material>> materials;
        for (const auto& [handle, asset] : assets)
        {
            (void)handle;
            if (!asset)
                continue;
            if (asset->GetAssetType() == AssetType::MeshSource)
            {
                const auto imported = asset.As<MeshSource>()->GetImportedMaterials();
                materials.insert(materials.end(), imported.begin(), imported.end());
            }
            else if (asset->GetAssetType() == AssetType::Material)
            {
                if (Ref<Material> material = asset.As<MaterialAsset>()->GetMaterial())
                    materials.push_back(std::move(material));
            }
        }

        // Handle -> {wanted by a colour slot, wanted by a data slot}.
        std::unordered_map<AssetHandle, std::pair<bool, bool>> wanted;
        const auto note = [&wanted](const ImportedMaterialCodec::TextureRef& ref, bool colour)
        {
            if (static_cast<u64>(ref.Handle) == 0)
                return;
            auto& [asColour, asData] = wanted[ref.Handle];
            (colour ? asColour : asData) = true;
        };
        for (const auto& desc : ImportedMaterialCodec::Describe(materials))
        {
            if (!desc.Present)
                continue;
            note(desc.Albedo, true);
            note(desc.Emissive, true);
            note(desc.MetallicRoughness, false);
            note(desc.Normal, false);
            note(desc.AO, false);
            note(desc.Thickness, false); // a thickness, not a colour (#1242)
        }

        std::unordered_map<AssetHandle, bool> intents;
        intents.reserve(wanted.size());
        for (const auto& [handle, slots] : wanted)
        {
            const auto [asColour, asData] = slots;
            if (asColour && asData)
            {
                OLO_CORE_WARN("AssetPackBuilder: texture {} fills both a colour slot (base colour / emissive) and a "
                              "linear data slot (normal / metallic-roughness / AO / thickness); cooking it sRGB. Give it a "
                              ".oloimport ColorSpace to decide explicitly.",
                              static_cast<u64>(handle));
            }
            intents.emplace(handle, asColour);
        }
        return intents;
    }

    AssetPackBuilder::BuildResult AssetPackBuilder::BuildImpl(Ref<AssetManagerBase> assetManager, const BuildSettings& settings, ProgressRange progress, const std::atomic<bool>* cancelToken)
    {
        OLO_PROFILE_FUNCTION();

        // ONE BUILD AT A TIME. A build installs process-global texture state -- the
        // cook switch and the colour-space intents (#1462) -- for its duration, so a
        // second build entering here would cook against the first one's intents, or
        // against none once the first one's scope had cleared them.
        static std::mutex s_BuildMutex;
        std::scoped_lock buildLock(s_BuildMutex);

        progress = 0.0f;

        BuildResult result;
        result.m_OutputPath = settings.m_OutputPath;

        try
        {
            // Check for cancellation before starting
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: Build cancelled before starting");
                return { false, "Build cancelled by user", 0, 0, {} };
            }

            // Validate assets if requested
            if (settings.m_ValidateAssets)
            {
                OLO_CORE_INFO("AssetPackBuilder: Validating assets...");
                if (!ValidateAssets(assetManager))
                {
                    result.m_ErrorMessage = "Asset validation failed";
                    return result;
                }
                progress = 0.1f;

                // Check for cancellation after validation
                if (cancelToken && cancelToken->load(std::memory_order_acquire))
                {
                    OLO_CORE_INFO("AssetPackBuilder: Build cancelled after validation");
                    return { false, "Build cancelled by user", 0, 0, {} };
                }
            }

            // Create output directory if it doesn't exist
            std::filesystem::create_directories(settings.m_OutputPath.parent_path());

            PackScratchDirectory scratch;

            // Initialize asset pack file structure
            AssetPackFile assetPackFile;

            // The index table starts immediately after the header
            assetPackFile.Header.IndexOffset = AssetPackFile::FileHeaderRecordSize;

            // The script module, read ONCE: the data is placed after it, so the layout
            // must be planned around the module the writer writes, and a pack built
            // without it must not leave room for it.
            const ScopedBuffer scriptModuleBinary(settings.m_IncludeScriptModule ? GetScriptModuleBinary() : Buffer{});
            if (settings.m_IncludeScriptModule)
            {
                OLO_CORE_INFO("AssetPackBuilder: Script module binary size: {} bytes", scriptModuleBinary.Size());
            }

            // Serialize all assets. Enable the texture cook policy (#440) for the duration
            // of serialization so uncompressed source textures get BC-compressed into
            // embedded .olotex blobs when m_CompressAssets is set. The guard resets it on
            // every exit path (success, error, or the exception handler below).
            OLO_CORE_INFO("AssetPackBuilder: Serializing assets... (texture compression: {})", settings.m_CompressAssets ? "on" : "off");
            struct TextureCookScope
            {
                explicit TextureCookScope(bool enabled)
                {
                    TextureSerializer::SetAssetPackCompressionEnabled(enabled);
                    // Let HDR textures cook on the GPU for the duration of the build
                    // (#624 item 3). This runs on a worker, so the encoder marshals each
                    // level to the context thread through the game thread's task queue
                    // and blocks; if nothing drains that queue it gives up once, latches
                    // off and the rest of the bake finishes on the CPU encoder.
                    // TextureCompression::GetBC6HEncodeCounts() reports which ran.
                    if (enabled)
                        BC6HGpu::RegisterWithTextureCompression();
                }
                ~TextureCookScope()
                {
                    BC6HGpu::UnregisterFromTextureCompression();
                    TextureSerializer::SetAssetPackCompressionEnabled(false);
                }
                TextureCookScope(const TextureCookScope&) = delete;
                TextureCookScope& operator=(const TextureCookScope&) = delete;
            } cookScope(settings.m_CompressAssets);

            // Cook every texture in the colour space of the material slots that use it,
            // not the one its file name suggests (issue #1462). Cleared on every exit path.
            struct ColorSpaceIntentScope
            {
                explicit ColorSpaceIntentScope(std::unordered_map<AssetHandle, bool> intents)
                {
                    TextureSerializer::SetAssetPackColorSpaceIntents(std::move(intents));
                }
                ~ColorSpaceIntentScope()
                {
                    TextureSerializer::SetAssetPackColorSpaceIntents({});
                }
                ColorSpaceIntentScope(const ColorSpaceIntentScope&) = delete;
                ColorSpaceIntentScope& operator=(const ColorSpaceIntentScope&) = delete;
            } colorSpaceScope(CollectTextureColorSpaceIntents(assetManager->GetLoadedAssets()));

            if (!SerializeAllAssets(assetManager, assetPackFile, scratch.GetPath(), scriptModuleBinary.Size(), result, progress, cancelToken))
            {
                // A failed record has named itself; only a cancel arrives here without a message.
                if (result.m_ErrorMessage.empty())
                    result.m_ErrorMessage = "Failed to serialize assets or build was cancelled";
                return result;
            }

            progress = 0.8f;

            // Check for cancellation after serialization
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: Build cancelled after asset serialization");
                return { false, "Build cancelled by user", 0, 0, {} };
            }

            progress = 0.9f;

            // Serialize the pack to file
            OLO_CORE_INFO("AssetPackBuilder: Writing asset pack to: {}", settings.m_OutputPath.string());

            FileStreamWriter writer(settings.m_OutputPath);
            if (!writer.IsStreamGood())
            {
                result.m_ErrorMessage = "Failed to create output file: " + settings.m_OutputPath.string();
                return result;
            }

            // Write header
            writer.WriteRaw(assetPackFile.Header.MagicNumber);
            writer.WriteRaw(assetPackFile.Header.Version);
            writer.WriteRaw(assetPackFile.Header.BuildVersion);
            writer.WriteRaw(assetPackFile.Header.IndexOffset);

            // Write index
            writer.WriteRaw(assetPackFile.Index.AssetCount);
            writer.WriteRaw(assetPackFile.Index.SceneCount);
            writer.WriteRaw(assetPackFile.Index.PackedAppBinaryOffset);
            writer.WriteRaw(assetPackFile.Index.PackedAppBinarySize);

            // Write asset infos — field order must match AssetPack::Load read order
            for (const auto& assetInfo : assetPackFile.AssetInfos)
            {
                writer.WriteRaw(assetInfo.Handle);
                writer.WriteRaw(assetInfo.PackedOffset);
                writer.WriteRaw(assetInfo.PackedSize);
                writer.WriteRaw(assetInfo.Type);
                writer.WriteRaw(assetInfo.Flags);
            }

            // Write scene infos
            for (const auto& sceneInfo : assetPackFile.SceneInfos)
            {
                writer.WriteRaw(sceneInfo.Handle);
                writer.WriteRaw(sceneInfo.PackedOffset);
                writer.WriteRaw(sceneInfo.PackedSize);
                writer.WriteRaw(sceneInfo.Flags);

                // Write scene assets map
                u32 sceneAssetCount = static_cast<u32>(sceneInfo.Assets.size());
                writer.WriteRaw(sceneAssetCount);
                for (const auto& [handle, assetInfo] : sceneInfo.Assets)
                {
                    writer.WriteRaw(handle);
                    writer.WriteRaw(assetInfo.Handle);
                    writer.WriteRaw(assetInfo.PackedOffset);
                    writer.WriteRaw(assetInfo.PackedSize);
                    writer.WriteRaw(assetInfo.Type);
                    writer.WriteRaw(assetInfo.Flags);
                }
            }

            // Write script module binary
            writer.WriteRaw(static_cast<u32>(scriptModuleBinary.Size()));
            if (scriptModuleBinary.Size() > 0)
            {
                writer.WriteData(reinterpret_cast<const char*>(scriptModuleBinary.Data()), scriptModuleBinary.Size());
            }

            // THE PLAN AGAINST THE STREAM (#1533). Every offset in the index was
            // planned before a byte was written, so the writer must stand exactly
            // where the plan put the first asset, and at each asset's recorded offset
            // as its bytes are copied in. A pack whose index names the wrong bytes
            // loads as garbage asset by asset -- the shipped dog lost its coat, eyes
            // and skin profiles -- so a mismatch fails the build instead.
            std::unordered_map<u64, u64> plannedOffsets;
            u64 plannedEnd = assetPackFile.TempDataStartOffset;
            for (const auto& assetInfo : assetPackFile.AssetInfos)
            {
                if (assetInfo.Type == AssetType::Scene)
                    continue;
                plannedOffsets.emplace(static_cast<u64>(assetInfo.Handle), assetInfo.PackedOffset);
                plannedEnd = std::max(plannedEnd, assetInfo.PackedOffset + assetInfo.PackedSize);
            }
            for (const auto& sceneInfo : assetPackFile.SceneInfos)
            {
                plannedOffsets.insert_or_assign(static_cast<u64>(sceneInfo.Handle), sceneInfo.PackedOffset);
                plannedEnd = std::max(plannedEnd, sceneInfo.PackedOffset + sceneInfo.PackedSize);
            }
            if (const u64 position = writer.GetStreamPosition(); position != assetPackFile.TempDataStartOffset)
            {
                result.m_ErrorMessage = std::format("Asset pack layout mismatch: the index places the first asset at byte {}, "
                                                    "but the header, index and script module end at byte {}",
                                                    assetPackFile.TempDataStartOffset, position);
                OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                return result;
            }

            // Write actual asset data from temporary files
            for (const auto& [handle, tempFilePath] : assetPackFile.TempAssetFiles)
            {
                if (const auto planned = plannedOffsets.find(static_cast<u64>(handle));
                    planned == plannedOffsets.end() || planned->second != writer.GetStreamPosition())
                {
                    result.m_ErrorMessage = std::format("Asset pack layout mismatch: asset {} is recorded at byte {} but "
                                                        "would be written at byte {}",
                                                        static_cast<u64>(handle),
                                                        planned == plannedOffsets.end() ? u64{ 0 } : planned->second,
                                                        writer.GetStreamPosition());
                    OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                    return result;
                }
                if (std::filesystem::exists(tempFilePath))
                {
                    // Read the temporary file and write its contents to the main pack file
                    if (std::ifstream tempFile(tempFilePath, std::ios::binary); tempFile.is_open())
                    {
                        // Get file size
                        tempFile.seekg(0, std::ios::end);
                        sizet fileSize = tempFile.tellg();
                        tempFile.seekg(0, std::ios::beg);

                        // Read and write data in chunks
                        constexpr sizet bufferSize = 8192;
                        char buffer[bufferSize];
                        sizet remainingBytes = fileSize;

                        while (remainingBytes > 0)
                        {
                            const sizet bytesToRead = std::min(bufferSize, remainingBytes);
                            tempFile.read(buffer, static_cast<std::streamsize>(bytesToRead));

                            // gcount() reflects what was actually read; on a short read or error
                            // it is less than requested, so never write the stale tail of the buffer.
                            const sizet actualBytesRead = static_cast<sizet>(tempFile.gcount());
                            if (actualBytesRead > 0)
                            {
                                writer.WriteData(buffer, actualBytesRead);
                                remainingBytes -= actualBytesRead;
                            }

                            // Bail out if the stream went bad / hit EOF before all expected bytes
                            // were read, rather than spinning forever writing nothing.
                            if (actualBytesRead < bytesToRead)
                            {
                                result.m_ErrorMessage =
                                    "Failed to read temporary asset file: " + tempFilePath.string();
                                // Best-effort cleanup: close the stream so the temp
                                // file is no longer held open, then remove it so we
                                // don't leak entries on every failed build.
                                tempFile.close();
                                std::error_code removeEc;
                                std::filesystem::remove(tempFilePath, removeEc);
                                return result;
                            }
                        }

                        tempFile.close();
                    }
                    else
                    {
                        OLO_CORE_ERROR("AssetPackBuilder: Failed to read temporary file: {}", tempFilePath.string());
                    }

                    // Clean up temporary file
                    std::filesystem::remove(tempFilePath);
                }
                else
                {
                    OLO_CORE_ERROR("AssetPackBuilder: Temporary file not found: {}", tempFilePath.string());
                }
            }

            // Clear temporary file list
            assetPackFile.TempAssetFiles.clear();

            // ...and the last asset's bytes end where its record says they do.
            if (const u64 position = writer.GetStreamPosition(); position != plannedEnd)
            {
                result.m_ErrorMessage = std::format("Asset pack layout mismatch: the index ends the data at byte {}, but {} "
                                                    "bytes were written",
                                                    plannedEnd, position);
                OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                return result;
            }

            if (!writer.IsStreamGood())
            {
                result.m_ErrorMessage = "Failed to write asset pack file";
                return result;
            }

            // Copy localization files alongside the .olopack as loose files.
            // They aren't asset-manager assets (LocalizationManager owns
            // them directly), so they need a side-channel into the shipped
            // game's working directory. The convention is:
            //   <project>/assets/localization/*.ololocale
            //     → <output dir>/assets/localization/*.ololocale
            // Failures are logged but don't fail the overall build —
            // localization is shippable in isolation if the user catches
            // the warning.
            if (settings.m_IncludeLocalizationFiles)
            {
                auto srcDir = Project::GetAssetDirectory() / "localization";
                std::error_code ec;
                if (std::filesystem::is_directory(srcDir, ec))
                {
                    auto dstDir = settings.m_OutputPath.parent_path() / "assets" / "localization";
                    std::error_code ecMkdir;
                    std::filesystem::create_directories(dstDir, ecMkdir);
                    if (ecMkdir)
                    {
                        // Failing to create the destination dir means every
                        // subsequent copy_file would fail too — bail with one
                        // diagnostic rather than spamming N per-file warnings.
                        OLO_CORE_WARN("AssetPackBuilder: cannot create localization output dir '{}': {} — skipping locale bundling",
                                      dstDir.string(), ecMkdir.message());
                    }
                    else
                    {
                        u32 copied = 0;
                        // Use a separate error_code for the iterator and yet
                        // another for each copy so a failure on one entry doesn't
                        // poison the rest of the loop — sharing `ec` across
                        // operations would silently skip every subsequent file
                        // once the first failure left `ec` set.
                        std::error_code ecIter;
                        for (const auto& entry : std::filesystem::directory_iterator(srcDir, ecIter))
                        {
                            if (ecIter)
                                break;
                            if (std::error_code ecEntry; !entry.is_regular_file(ecEntry) || ecEntry)
                                continue;
                            if (entry.path().extension() != ".ololocale")
                                continue;
                            std::error_code ecCopy;
                            std::filesystem::copy_file(
                                entry.path(),
                                dstDir / entry.path().filename(),
                                std::filesystem::copy_options::overwrite_existing,
                                ecCopy);
                            if (!ecCopy)
                                ++copied;
                            else
                                OLO_CORE_WARN("AssetPackBuilder: failed to copy '{}': {}", entry.path().string(), ecCopy.message());
                        }
                        // Distinguish "0 files" from "iteration failed". The
                        // loop's `if (ecIter) break;` exits on the first
                        // iterator error, but the success summary below
                        // would otherwise hide the failure.
                        if (ecIter)
                            OLO_CORE_WARN("AssetPackBuilder: directory iteration over '{}' failed: {} — partial bundle ({} file(s)) emitted",
                                          srcDir.string(), ecIter.message(), copied);
                        OLO_CORE_INFO("AssetPackBuilder: bundled {} .ololocale file(s) to '{}'", copied, dstDir.string());
                    }
                }
                else
                {
                    OLO_CORE_INFO("AssetPackBuilder: no localization directory at '{}' — skipping locale bundling", srcDir.string());
                }
            }

            progress = 1.0f;

            // Success!
            result.m_Success = true;
            result.m_AssetCount = assetPackFile.Index.AssetCount;
            result.m_SceneCount = assetPackFile.Index.SceneCount;

            OLO_CORE_INFO("AssetPackBuilder: Successfully built asset pack with {} assets, {} scenes",
                          result.m_AssetCount, result.m_SceneCount);

            return result;
        }
        catch (const std::exception& e)
        {
            result.m_ErrorMessage = "Exception during build: " + std::string(e.what());
            OLO_CORE_ERROR("AssetPackBuilder: Exception during build: {}", e.what());
            return result;
        }
    }

    static std::unordered_set<AssetHandle> CollectSceneTextureSources(const std::unordered_map<AssetHandle, Ref<Asset>>& assets)
    {
        std::unordered_set<AssetHandle> sources;
        const auto note = [&sources](const Ref<Texture2D>& texture)
        {
            if (texture && texture->GetHandle() != 0 && !PlaceholderAssetManager::IsPlaceholderAsset(texture))
                sources.insert(texture->GetHandle());
        };
        for (const auto& [handle, asset] : assets)
        {
            Ref<Scene> scene;
            if (asset->GetAssetType() == AssetType::Scene)
                scene = asset.As<Scene>();
            else if (asset->GetAssetType() == AssetType::Prefab)
                scene = asset.As<Prefab>()->GetScene();
            if (!scene)
                continue;

            for (const auto& [entity, sprite] : scene->GetAllEntitiesWith<SpriteRendererComponent>().each())
                note(sprite.Texture);
            for (const auto& [entity, image] : scene->GetAllEntitiesWith<UIImageComponent>().each())
                note(image.m_Texture);
            for (const auto& [entity, panel] : scene->GetAllEntitiesWith<UIPanelComponent>().each())
                note(panel.m_BackgroundTexture);
            for (const auto& [entity, decal] : scene->GetAllEntitiesWith<DecalComponent>().each())
            {
                note(decal.m_AlbedoTexture);
                note(decal.m_NormalTexture);
                note(decal.m_RMATexture);
                note(decal.m_EmissiveTexture);
            }
        }
        return sources;
    }

    [[nodiscard]] bool AssetPackBuilder::SerializeAllAssets(Ref<AssetManagerBase> assetManager, AssetPackFile& assetPackFile, const std::filesystem::path& scratchDirectory, u64 scriptModuleSize, BuildResult& result, ProgressRange progress, const std::atomic<bool>* cancelToken)
    {
        OLO_PROFILE_FUNCTION();

        // Get all loaded assets from the asset manager
        auto loadedAssets = assetManager->GetLoadedAssets();
        auto sceneTextureSources = CollectSceneTextureSources(loadedAssets);
        // A selected scene or prefab must not silently fall back to default
        // styling in the player. A theme may use a font and a source icon.
        for (const auto& [handle, asset] : loadedAssets)
        {
            if (asset->GetAssetType() == AssetType::UITheme)
            {
                for (const auto& [key, style] : asset.As<UITheme>()->Styles())
                {
                    if (style.Icon != 0)
                        sceneTextureSources.insert(style.Icon);
                    if (style.Font != 0 && (!loadedAssets.contains(style.Font) || loadedAssets.at(style.Font)->GetAssetType() != AssetType::Font))
                    {
                        result.m_ErrorMessage = std::format("UI theme {} style '{}' requires font {} in the pack", static_cast<u64>(handle), key, static_cast<u64>(style.Font));
                        return false;
                    }
                }
            }
            Ref<Scene> scene;
            if (asset->GetAssetType() == AssetType::Scene)
                scene = asset.As<Scene>();
            else if (asset->GetAssetType() == AssetType::Prefab)
                scene = asset.As<Prefab>()->GetScene();
            if (!scene)
                continue;
            for (const auto& [entity, binding] : scene->GetAllEntitiesWith<UIDataComponent>().each())
            {
                const auto theme = binding.m_Theme;
                if (theme != 0 && (!loadedAssets.contains(theme) || loadedAssets.at(theme)->GetAssetType() != AssetType::UITheme ||
                                   !loadedAssets.at(theme).As<UITheme>()->Styles().contains(binding.m_Style)))
                {
                    result.m_ErrorMessage = std::format("Include UI theme {} with style '{}' in the pack", static_cast<u64>(theme), binding.m_Style);
                    return false;
                }
            }
        }
        for (const auto handle : sceneTextureSources)
        {
            const auto asset = loadedAssets.find(handle);
            if (asset == loadedAssets.end() || asset->second->GetAssetType() != AssetType::Texture2D)
            {
                result.m_ErrorMessage = std::format("Scene texture {} is missing from the pack input registry; include it with the scene",
                                                    static_cast<u64>(handle));
                OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                return false;
            }
        }

        assetPackFile.Index.AssetCount = static_cast<u32>(loadedAssets.size());
        assetPackFile.Index.SceneCount = 0; // Will be calculated as we process

        f32 assetProgress = 0.1f;                                            // Start from validation progress
        f32 progressPerAsset = 0.7f / static_cast<f32>(loadedAssets.size()); // Reserve 0.7 for asset processing

        std::unordered_set<AssetHandle> processedAssets;

        // First pass: Create asset info structures and count assets
        for (const auto& [handle, asset] : loadedAssets)
        {
            // Check for cancellation at the start of each asset processing
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: SerializeAllAssets cancelled during first pass");
                return false;
            }

            if (processedAssets.find(handle) != processedAssets.end())
                continue;

            processedAssets.insert(handle);

            // Create asset info
            AssetPackFile::AssetInfo assetInfo;
            assetInfo.Handle = handle;
            assetInfo.Type = static_cast<AssetType>(asset->GetAssetType());
            assetInfo.PackedOffset = 0; // Will be calculated during serialization pass
            assetInfo.PackedSize = 0;   // Will be calculated during serialization pass
            assetInfo.Flags = 0;

            // Count scenes separately
            if (assetInfo.Type == AssetType::Scene)
            {
                ++assetPackFile.Index.SceneCount;

                // Create scene info
                AssetPackFile::SceneInfo sceneInfo;
                sceneInfo.Handle = handle;
                sceneInfo.PackedOffset = 0; // Will be calculated during serialization pass
                sceneInfo.PackedSize = 0;   // Will be calculated during serialization pass
                assetPackFile.SceneInfos.push_back(sceneInfo);
            }

            assetPackFile.AssetInfos.push_back(assetInfo);

            assetProgress += progressPerAsset * 0.5f; // Use half progress for first pass
            progress = assetProgress;
        }

        // Second pass: Actually serialize assets and calculate offsets/sizes
        // We calculate the data layout first, then write everything in order. The
        // sizes are the ON-DISK record sizes, never sizeof() of the structs (#1533).
        const u64 headerSize = AssetPackFile::FileHeaderRecordSize;
        const u64 indexSize = AssetPackFile::IndexTableRecordSize;
        const u64 assetInfosSize = assetPackFile.AssetInfos.size() * AssetPackFile::AssetInfoRecordSize;
        u64 sceneInfosSize = 0;
        for (const auto& sceneInfo : assetPackFile.SceneInfos)
        {
            sceneInfosSize += AssetPackFile::SceneInfoRecordSize;
            sceneInfosSize += sceneInfo.Assets.size() * AssetPackFile::SceneAssetRecordSize;
        }

        const u64 scriptBinarySize = sizeof(u32) + scriptModuleSize; // Size field + data

        const u64 assetDataStartOffset = headerSize + indexSize + assetInfosSize + sceneInfosSize + scriptBinarySize;
        assetPackFile.TempDataStartOffset = assetDataStartOffset;
        u64 currentOffset = assetDataStartOffset;

        // EVERY ASSET THE SERIALIZERS WILL READ, resident first -- loaded on the
        // game thread. A serializer reads its asset (and a material its textures)
        // through the editor's AssetManager, which loads whatever is not resident,
        // GPU resources and all, on the caller's thread: this worker. Loaded here,
        // every one of those reads hits the cache.
        {
            std::vector<AssetHandle> handles;
            handles.reserve(assetPackFile.AssetInfos.size() + assetPackFile.SceneInfos.size());
            for (const auto& assetInfo : assetPackFile.AssetInfos)
            {
                handles.push_back(assetInfo.Handle);
            }
            for (const auto& sceneInfo : assetPackFile.SceneInfos)
            {
                handles.push_back(sceneInfo.Handle);
            }
            // A cancelled preload falls through to the serialize loop, whose own
            // check ends the build.
            (void)ForEachOnGameThread(handles.size(), cancelToken, "AssetPackBuilder::PreloadForSerialize",
                                      [&handles](sizet i)
                                      { (void)AssetManager::GetAsset<Asset>(handles[i]); });
        }

        // Create temporary files for each asset and calculate sizes
        std::vector<std::pair<AssetHandle, std::filesystem::path>> tempAssetFiles;

        // Process regular assets
        for (auto& assetInfo : assetPackFile.AssetInfos)
        {
            // Check for cancellation at the start of each asset serialization
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: SerializeAllAssets cancelled during second pass");
                // Clean up any temporary files created so far
                for (const auto& [handle, tempPath] : tempAssetFiles)
                {
                    std::error_code ec;
                    std::filesystem::remove(tempPath, ec);
                }
                return false;
            }

            if (assetInfo.Type == AssetType::Scene)
                continue; // Scenes are handled separately

            // Create a temporary file for this asset
            const auto tempPath = scratchDirectory / ("olo_asset_" + std::to_string(assetInfo.Handle) + ".tmp");
            FileStreamWriter tempWriter(tempPath);

            // Record the starting position
            assetInfo.PackedOffset = currentOffset;

            // Serialize the asset
            const auto metadata = assetManager->GetAssetMetadata(assetInfo.Handle);
            const bool embedSceneSource = assetInfo.Type == AssetType::Texture2D && !metadata.FilePath.empty() &&
                                          sceneTextureSources.contains(assetInfo.Handle) &&
                                          !TextureSerializer::IsCookedSource(metadata.FilePath);
            AssetSerializationInfo serializationInfo;
            bool serialized;
            if (embedSceneSource)
                serialized = TextureSerializer::SerializeSceneTextureSource(assetInfo.Handle, tempWriter, serializationInfo, metadata);
            else if (assetInfo.Type == AssetType::Prefab)
                serialized = PrefabSerializer().SerializeToAssetPack(loadedAssets.at(assetInfo.Handle).As<Prefab>(), tempWriter, serializationInfo);
            else if (assetInfo.Type == AssetType::UITheme)
                serialized = UIThemeSerializer().SerializeToAssetPack(loadedAssets.at(assetInfo.Handle).As<UITheme>(), tempWriter, serializationInfo);
            else
                serialized = AssetImporter::SerializeToAssetPack(assetInfo.Handle, tempWriter, serializationInfo);
            if (serialized)
            {
                if (embedSceneSource)
                    assetInfo.Flags |= AssetPackFile::TextureWithSceneSource;
                assetInfo.PackedSize = serializationInfo.Size;
                result.m_Records.Add(AssetRecord{ assetInfo.Handle, assetInfo.Type, FString(metadata.FilePath.generic_string()),
                                                  assetInfo.PackedOffset, assetInfo.PackedSize, serializationInfo.TextureFormat,
                                                  serializationInfo.TextureSRGB, serializationInfo.TextureWidth, serializationInfo.TextureHeight });
                tempAssetFiles.emplace_back(assetInfo.Handle, tempPath);
                currentOffset += assetInfo.PackedSize;
            }
            else
            {
                // The asset loaded but its record could not be written. Packing on
                // would ship an index entry with no bytes behind it, which the
                // runtime fails to read, so the build fails here and says which.
                result.m_ErrorMessage = std::format("Failed to write asset {} ({}, {}) into the pack", static_cast<u64>(assetInfo.Handle),
                                                    metadata.FilePath.generic_string(),
                                                    AssetUtils::AssetTypeToString(assetInfo.Type));
                OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                return false; // the scratch directory, and every staged record in it, is removed by its owner
            }

            assetProgress += progressPerAsset * 0.5f; // Use remaining progress for second pass
            progress = assetProgress;
        }

        // Process scene assets
        for (auto& sceneInfo : assetPackFile.SceneInfos)
        {
            // Check for cancellation at the start of each scene processing
            if (cancelToken && cancelToken->load(std::memory_order_acquire))
            {
                OLO_CORE_INFO("AssetPackBuilder: SerializeAllAssets cancelled during scene processing");
                // Clean up any temporary files created so far
                for (const auto& [handle, tempPath] : tempAssetFiles)
                {
                    std::error_code ec;
                    std::filesystem::remove(tempPath, ec);
                }
                return false;
            }

            // Create a temporary file for this scene
            const auto tempPath = scratchDirectory / ("olo_scene_" + std::to_string(sceneInfo.Handle) + ".tmp");
            FileStreamWriter tempWriter(tempPath);

            // Record the starting position
            sceneInfo.PackedOffset = currentOffset;

            // Serialize the scene asset
            AssetSerializationInfo serializationInfo;
            // Dependency collection used this loaded snapshot. A cached scene in
            // the active editor can still contain a different set of handles.
            if (SceneAssetSerializer().SerializeToAssetPack(loadedAssets.at(sceneInfo.Handle).As<Scene>(), tempWriter, serializationInfo))
            {
                sceneInfo.PackedSize = serializationInfo.Size;
                const auto metadata = assetManager->GetAssetMetadata(sceneInfo.Handle);
                result.m_Records.Add(AssetRecord{ sceneInfo.Handle, AssetType::Scene, FString(metadata.FilePath.generic_string()),
                                                  sceneInfo.PackedOffset, sceneInfo.PackedSize });
                tempAssetFiles.emplace_back(sceneInfo.Handle, tempPath);
                currentOffset += sceneInfo.PackedSize;
            }
            else
            {
                const auto metadata = assetManager->GetAssetMetadata(sceneInfo.Handle);
                result.m_ErrorMessage = std::format("Failed to write scene {} ({}) into the pack", static_cast<u64>(sceneInfo.Handle),
                                                    metadata.FilePath.generic_string());
                OLO_CORE_ERROR("AssetPackBuilder: {}", result.m_ErrorMessage);
                return false;
            }
        }

        // Store the temporary files for writing later
        assetPackFile.TempAssetFiles = std::move(tempAssetFiles);

        OLO_CORE_INFO("AssetPackBuilder: Serialized {} assets ({} scenes), total size: {} bytes",
                      assetPackFile.Index.AssetCount, assetPackFile.Index.SceneCount, currentOffset - assetDataStartOffset);

        return true;
    }

    [[nodiscard]] bool AssetPackBuilder::ValidateAssets(Ref<AssetManagerBase> assetManager)
    {
        OLO_PROFILE_FUNCTION();

        auto loadedAssets = assetManager->GetLoadedAssets();

        for (const auto& [handle, asset] : loadedAssets)
        {
            if (!asset)
            {
                OLO_CORE_ERROR("AssetPackBuilder: Null asset found with handle: {}", handle);
                return false;
            }

            // Check if asset type is valid
            auto assetType = asset->GetAssetType();
            if (assetType == AssetType::None)
            {
                OLO_CORE_ERROR("AssetPackBuilder: Asset with handle {} has invalid type", handle);
                return false;
            }

            // Additional validation could be added here
            // For example, checking if required asset dependencies are available
        }

        OLO_CORE_INFO("AssetPackBuilder: Asset validation passed for {} assets", loadedAssets.size());
        return true;
    }

    Buffer AssetPackBuilder::GetScriptModuleBinary()
    {
        OLO_PROFILE_FUNCTION();

        if (auto project = Project::GetActive())
        {
            auto scriptModulePath = project->GetConfig().ScriptModulePath;
            if (!scriptModulePath.empty() && std::filesystem::exists(scriptModulePath))
            {
                OLO_CORE_INFO("AssetPackBuilder: Loading script module from: {}", scriptModulePath.string());
                return FileSystem::ReadFileBinary(scriptModulePath);
            }
        }

        OLO_CORE_INFO("AssetPackBuilder: No script module found");
        return {};
    }
} // namespace OloEngine
