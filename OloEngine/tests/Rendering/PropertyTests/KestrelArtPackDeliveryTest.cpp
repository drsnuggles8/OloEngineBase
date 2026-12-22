// OLO_TEST_LAYER: L8
// KESTREL's generated models reference one shared material library through "../" paths (#1930).
// The shipping runtime has only the asset pack: the packed hut must still carry every library map
// its glTF names, and the model's saved import settings. Loose import resolves the maps inside the
// project's asset directory; the pack writer must resolve and store the same files. The glTF's
// material bindings and the sidecar are the references.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestTempDir.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "TestPaths.h"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        const fs::path kHut = "Assets/Models/Buildings/Hut/Hut.gltf";

        // Every submesh whose glTF material names a colour map has a loaded, non-placeholder one.
        sizet CheckMaps(const Ref<MeshSource>& mesh, const Json& gltf)
        {
            sizet checked = 0;
            for (i32 submesh = 0; submesh < mesh->GetSubmeshes().Num(); ++submesh)
            {
                const Ref<Material> material = mesh->GetImportedMaterialForSubmesh(submesh);
                EXPECT_TRUE(material);
                if (!material)
                    continue;
                for (const auto& entry : gltf.at("materials"))
                {
                    if (entry.value("name", std::string()) != material->GetName().ToView() || !entry["pbrMetallicRoughness"].contains("baseColorTexture"))
                        continue;
                    SCOPED_TRACE(material->GetName().ToView());
                    const Ref<Texture2D> albedo = material->GetAlbedoMap();
                    EXPECT_TRUE(albedo && albedo->IsLoaded() && !PlaceholderAssetManager::IsPlaceholderAsset(albedo));
                    EXPECT_TRUE(material->GetNormalMap()) << "the library normal map is missing";
                    ++checked;
                }
            }
            return checked;
        }

        class KestrelArtPackDelivery : public RendererAttachedTest
        {
            void BuildScene() override {}
        };

        TEST_F(KestrelArtPackDelivery, TheHutKeepsItsLibraryMapsInAPack)
        {
            OLO_ENSURE_GPU_OR_SKIP();
            const fs::path kestrel = fs::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject";
            const fs::path root = TempDir() / "source";
            const fs::path package = TempDir() / "shipping";
            const fs::path pack = package / "Assets/AssetPack.olopack";
            for (const char* sub : { "Models/Buildings/Hut", "Materials/Library" })
            {
                fs::create_directories(root / "Assets" / sub);
                fs::copy(kestrel / "Assets" / sub, root / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            const Json gltf = Json::parse(std::ifstream(root / kHut));

            const struct RestoreProject
            {
                fs::path WorkingDirectory = fs::current_path();
                Ref<Project> Previous = Project::GetActive();
                Ref<AssetManagerBase> Manager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
                ~RestoreProject()
                {
                    fs::current_path(WorkingDirectory);
                    Project::RestoreActive(Previous, Manager);
                }
            } restore;
            ProjectConfig config;
            config.AssetDirectory = "Assets";
            fs::current_path(root);
            ASSERT_TRUE(Project::NewInMemory(root, config));
            AssetRegistry registry;
            AssetHandle hut = 0;
            {
                auto editor = Ref<EditorAssetManager>::Create();
                editor->Initialize(false);
                Project::SetAssetManager(editor);
                hut = editor->ImportAsset(root / kHut);
                ASSERT_NE(static_cast<u64>(hut), 0u);
                const auto loose = AssetManager::GetAsset<MeshSource>(hut);
                ASSERT_TRUE(loose);
                EXPECT_GT(CheckMaps(loose, gltf), 0u) << "loose import";
                // The saved import settings (Hut.gltf.oloimport) ride on the source.
                EXPECT_EQ(loose->GetImportSettings().PruneIslands, std::optional<bool>(true));
                ASSERT_TRUE(editor->SerializeAssetRegistry());
                ASSERT_TRUE(registry.Deserialize(root / "AssetRegistry.oar"));
                AssetPackBuilder::BuildSettings settings;
                settings.m_OutputPath = pack;
                settings.m_IncludeScriptModule = false;
                settings.m_IncludeLocalizationFiles = false;
                std::atomic<f32> progress{ 0.0f };
                const auto result = AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
                ASSERT_TRUE(result.m_Success) << result.m_ErrorMessage;
                ASSERT_EQ(result.m_FailedAssetCount, 0u);
            }
            Project::Unload();
            fs::current_path(package);
            fs::remove_all(root);
            ASSERT_TRUE(Project::NewInMemory(package, config));
            auto runtime = Ref<RuntimeAssetManager>::Create(false);
            ASSERT_TRUE(runtime->LoadAssetPack(pack));
            Project::SetAssetManager(runtime);
            const auto packed = runtime->GetAsset(hut).As<MeshSource>();
            ASSERT_TRUE(packed);
            ASSERT_FALSE(PlaceholderAssetManager::IsPlaceholderAsset(packed));
            EXPECT_GT(CheckMaps(packed, gltf), 0u) << "packed";
            // ...and through the pack, so a packaged game builds the chain the validator measured.
            EXPECT_EQ(packed->GetImportSettings().PruneIslands, std::optional<bool>(true));
            EXPECT_FALSE(packed->GetImportSettings().AutoLODEnabled.has_value());
        }
    } // namespace
} // namespace OloEngine::Tests
