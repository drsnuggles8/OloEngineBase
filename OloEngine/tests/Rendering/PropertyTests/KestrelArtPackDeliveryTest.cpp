// OLO_TEST_LAYER: L8
// KESTREL's generated models reference one shared material library through "../" paths (#1930).
// The shipping runtime has only the asset pack: a packed model must still carry every library map
// its glTF names, and its saved import settings. Covered: the hut, and every part of the three
// reference assets (#2147), which bring the scan-based sets and the trim sheets. Loose import resolves the maps inside the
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

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        struct Delivery
        {
            const char* Name;
            const char* Folder; // relative to Assets/
            std::vector<const char*> Models;
        };

        const Delivery kDeliveries[] = {
            { "Hut", "Models/Buildings/Hut", { "Hut" } },
            { "TicketOffice", "Models/Buildings/TicketOffice", { "TicketOffice", "TicketOfficeSnow" } },
            { "SingleChair", "Models/Lifts/SingleChair", { "SingleChairTower", "SingleChairCarrier", "SingleChairValleyStation", "SingleChairTopStation" } },
            { "SkiRack", "Models/Props/SkiRack", { "SkiRack" } },
        };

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
                    const auto delivered = [](const Ref<Texture2D>& map)
                    { return map && map->IsLoaded() && !PlaceholderAssetManager::IsPlaceholderAsset(map); };
                    EXPECT_TRUE(delivered(material->GetAlbedoMap())) << "the library colour map is missing";
                    EXPECT_TRUE(delivered(material->GetNormalMap())) << "the library normal map is missing";
                    EXPECT_TRUE(delivered(material->GetMetallicRoughnessMap())) << "the library ORM map is missing";
                    ++checked;
                }
            }
            return checked;
        }

        class KestrelArtPackDelivery : public RendererAttachedTest, public ::testing::WithParamInterface<Delivery>
        {
            void BuildScene() override {}
        };

        TEST_P(KestrelArtPackDelivery, KeepsItsLibraryMapsInAPack)
        {
            OLO_ENSURE_GPU_OR_SKIP();
            const fs::path kestrel = fs::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject";
            const fs::path root = TempDir() / "source";
            const fs::path package = TempDir() / "shipping";
            const fs::path pack = package / "Assets/AssetPack.olopack";
            const fs::path folder = fs::path("Assets") / GetParam().Folder;
            for (const char* sub : { GetParam().Folder, "Materials/Library" })
            {
                fs::create_directories(root / "Assets" / sub);
                fs::copy(kestrel / "Assets" / sub, root / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            struct Part
            {
                fs::path File;
                Json Gltf;
                AssetHandle Handle = 0;
            };
            std::vector<Part> parts;
            for (const char* model : GetParam().Models)
            {
                const fs::path file = folder / (std::string(model) + ".gltf");
                parts.push_back({ file, Json::parse(std::ifstream(root / file)) });
            }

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
            {
                auto editor = Ref<EditorAssetManager>::Create();
                editor->Initialize(false);
                Project::SetAssetManager(editor);
                for (Part& part : parts)
                {
                    SCOPED_TRACE(part.File.generic_string());
                    part.Handle = editor->ImportAsset(root / part.File);
                    ASSERT_NE(static_cast<u64>(part.Handle), 0u);
                    const auto loose = AssetManager::GetAsset<MeshSource>(part.Handle);
                    ASSERT_TRUE(loose);
                    EXPECT_GT(CheckMaps(loose, part.Gltf), 0u) << "loose import";
                    // The saved import settings (<Part>.gltf.oloimport) ride on the source.
                    EXPECT_EQ(loose->GetImportSettings().PruneIslands, std::optional<bool>(true));
                }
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
            for (const Part& part : parts)
            {
                SCOPED_TRACE(part.File.generic_string());
                const auto packed = runtime->GetAsset(part.Handle).As<MeshSource>();
                ASSERT_TRUE(packed);
                ASSERT_FALSE(PlaceholderAssetManager::IsPlaceholderAsset(packed));
                EXPECT_GT(CheckMaps(packed, part.Gltf), 0u) << "packed";
                // ...and through the pack, so a packaged game builds the chain the validator measured.
                EXPECT_EQ(packed->GetImportSettings().PruneIslands, std::optional<bool>(true));
                EXPECT_FALSE(packed->GetImportSettings().AutoLODEnabled.has_value());
            }
        }

        INSTANTIATE_TEST_SUITE_P(KestrelArt, KestrelArtPackDelivery, ::testing::ValuesIn(kDeliveries),
                                 [](const ::testing::TestParamInfo<Delivery>& info)
                                 { return std::string(info.param.Name); });
    } // namespace
} // namespace OloEngine::Tests
