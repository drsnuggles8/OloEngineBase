// OLO_TEST_LAYER: L3
//
// The materials a mesh was IMPORTED with must survive every container that persists a
// MeshSource (issue #629).
//
// Before this, `MeshSource::m_ImportedMaterials` — the vector every submesh's
// m_MaterialIndex addresses — was written by NOBODY: not by the asset pack
// (MeshSourceSerializer::SerializeToAssetPack wrote only the `TMap<u32, AssetHandle>`
// map, which the import path never populates) and not by the .omesh dev cache. The
// EDITOR masked it by re-importing the source file through Assimp on every warm-cache
// load purely to rebuild materials; a PACKED runtime has no source file and no Assimp,
// so every mesh in a shipped game rendered with the flat engine-default material —
// ship the game, lose every texture.
//
// These tests drive the production serializers end to end:
//   * asset pack  -> every submesh resolves to the SAME material (texture handles,
//     alpha mode + cutoff, factors, flags) it had before the round trip;
//   * .omesh      -> the same, through the cache the editor actually reads;
//   * the codec's own wire format -> every field round-trips (no GPU needed).
//
// The pack/.omesh cases need a GL context: they build real Texture2D assets (so the
// texture *handles* in the table are meaningful) and DeserializeFromAssetPack calls
// MeshSource::Build(). They SKIP cleanly on headless CI.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include "TestTempDir.h"
#include "TestAssetPackWriter.h"

#include "RenderPropertyTest.h" // OLO_ENSURE_GPU_OR_SKIP

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Asset/MeshCache.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Serialization/AssetPackFile.h"
#include "OloEngine/Serialization/FileStream.h"
#include "OloEngine/Serialization/ImportedMaterialCodec.h"
#include "OloEngine/Serialization/MeshBinarySerializer.h"
#include "TestPaths.h"

#include <stb_image/stb_image_write.h>

#include <glad/gl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iterator>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <optional>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

using namespace OloEngine;

namespace
{
    // A two-submesh quad pair: submesh 0 uses material 0, submesh 1 uses material 1,
    // submesh 2 re-uses material 0 — the deduplicated indexing MeshSource actually gets
    // from Model::CreateCombinedMeshSource.
    Ref<MeshSource> MakeTwoMaterialMesh()
    {
        TArray<Vertex> vertices;
        TArray<u32> indices;
        for (u32 s = 0; s < 3; ++s)
        {
            auto const baseVertex = static_cast<u32>(vertices.Num());
            auto const x = static_cast<f32>(s);
            vertices.Add(Vertex({ x + 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }));
            vertices.Add(Vertex({ x + 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }));
            vertices.Add(Vertex({ x + 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f }));
            vertices.Add(Vertex({ x + 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }));

            for (u32 i : { 0u, 1u, 2u, 2u, 3u, 0u })
            {
                indices.Add(baseVertex + i);
            }
        }

        auto meshSource = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));

        TArray<Submesh> submeshes;
        for (u32 s = 0; s < 3; ++s)
        {
            Submesh submesh;
            submesh.m_BaseVertex = s * 4;
            submesh.m_BaseIndex = s * 6;
            submesh.m_VertexCount = 4;
            submesh.m_IndexCount = 6;
            submesh.m_MaterialIndex = (s == 1) ? 1u : 0u;
            submesh.m_NodeName = "Submesh_" + std::to_string(s);
            submesh.m_BoundingBox = BoundingBox(glm::vec3(static_cast<f32>(s), 0.0f, 0.0f),
                                                glm::vec3(static_cast<f32>(s) + 1.0f, 1.0f, 0.0f));
            submeshes.Add(submesh);
        }
        meshSource->SetSubmeshes(submeshes);
        // Pack input must already have the index-corner order a decode returns.
        MeshOptimization::OptimizeMesh(*meshSource);
        return meshSource;
    }

    // A 1x1 texture registered as a memory-only asset, so it has a real AssetHandle —
    // which is exactly how a packed build addresses textures.
    Ref<Texture2D> MakeRegisteredTexture(u32 rgba, bool srgb)
    {
        TextureSpecification spec;
        spec.Width = 1;
        spec.Height = 1;
        spec.Format = ImageFormat::RGBA8;
        spec.SRGB = srgb;
        Ref<Texture2D> texture = Texture2D::Create(spec);
        if (!texture)
        {
            return nullptr;
        }
        texture->SetData(&rgba, sizeof(rgba));
        AssetManager::AddMemoryOnlyAsset(texture);
        return texture;
    }
} // namespace

class ImportedMaterialPackTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        m_TempDir = OloEngine::Tests::TempDir();

        std::error_code ec;
        fs::remove_all(m_TempDir, ec);
        fs::create_directories(m_TempDir / "Assets", ec);
        ASSERT_FALSE(ec) << "Failed to create temp dir: " << ec.message();

        const fs::path projectFile = m_TempDir / "Test.oloproj";
        {
            std::ofstream proj(projectFile);
            proj << "Project:\n"
                    "  Name: ImportedMaterialPackTest\n"
                    "  StartScene: \"\"\n"
                    "  AssetDirectory: \"Assets\"\n"
                    "  ScriptModulePath: \"\"\n";
        }
        ASSERT_TRUE(Project::Load(projectFile)) << "Project::Load failed for " << m_TempDir.string();

        m_AssetManager = Ref<EditorAssetManager>::Create();
        m_AssetManager->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(m_AssetManager);
    }

    void TearDown() override
    {
        m_AssetManager.Reset();
        std::error_code ec;
        fs::remove_all(m_TempDir, ec);
    }

    Ref<MeshSource> PackRoundTrip(AssetHandle handle)
    {
        const fs::path packPath = m_TempDir / "mesh.pack";
        MeshSourceSerializer serializer;
        AssetSerializationInfo info{};
        {
            FileStreamWriter writer(packPath);
            EXPECT_TRUE(writer.IsStreamGood());
            EXPECT_TRUE(serializer.SerializeToAssetPack(handle, writer, info));
        }

        AssetPackFile::AssetInfo assetInfo{};
        assetInfo.Handle = static_cast<AssetHandle>(0xBEEFULL);
        assetInfo.PackedOffset = info.Offset;
        assetInfo.PackedSize = info.Size;
        assetInfo.Type = AssetType::MeshSource;

        FileStreamReader reader(packPath);
        EXPECT_TRUE(reader.IsStreamGood());
        return serializer.DeserializeFromAssetPack(reader, assetInfo).As<MeshSource>();
    }

    // Two distinct, fully-specified materials, each with real (handled) textures.
    void BuildMaterials()
    {
        m_Albedo0 = MakeRegisteredTexture(0xFF0000FFu, /*srgb=*/true);
        m_Normal0 = MakeRegisteredTexture(0xFF8080FFu, /*srgb=*/false);
        m_MR0 = MakeRegisteredTexture(0xFF00FF00u, /*srgb=*/false);
        m_Albedo1 = MakeRegisteredTexture(0xFF00FF00u, /*srgb=*/true);
        m_Thickness0 = MakeRegisteredTexture(0xFF202020u, /*srgb=*/false);
        ASSERT_TRUE(m_Albedo0 && m_Normal0 && m_MR0 && m_Albedo1 && m_Thickness0);

        Ref<Material> stone = Material::CreatePBR("Stone", glm::vec3(0.6f, 0.5f, 0.4f), 0.25f, 0.7f);
        stone->SetAlbedoMap(m_Albedo0);
        stone->SetNormalMap(m_Normal0);
        stone->SetMetallicRoughnessMap(m_MR0);
        stone->SetAlphaMode(AlphaMode::Opaque);
        stone->SetNormalScale(0.5f);
        stone->SetOcclusionStrength(0.25f);
        stone->SetEmissiveFactor(glm::vec4(0.1f, 0.2f, 0.3f, 1.0f));
        stone->SetFlag(MaterialFlag::TwoSided, true);
        // A KHR_materials_volume thickness map (#1242): the measured map a skin
        // glTF carries. Codec v3 kept the factor and dropped the map, so the
        // second load shaded the whole surface at the factor (#1259).
        stone->SetThicknessFactor(0.02f);
        stone->SetThicknessMap(m_Thickness0);

        // The alpha-masked one — the material MaterialAsset's YAML could not express
        // (it carries neither AlphaMode nor AlphaCutoff), and the one that turns Sponza's
        // foliage into solid quads when it is lost.
        Ref<Material> foliage = Material::CreatePBR("Foliage", glm::vec3(0.2f, 0.9f, 0.3f), 0.0f, 0.9f);
        foliage->SetAlbedoMap(m_Albedo1);
        foliage->SetAlphaMode(AlphaMode::Mask);
        foliage->SetAlphaCutoff(0.37f);

        m_Materials = { stone, foliage };
    }

    void ExpectMaterialsMatch(const Ref<MeshSource>& unpacked)
    {
        ASSERT_TRUE(unpacked);
        ASSERT_EQ(unpacked->GetImportedMaterials().size(), m_Materials.size())
            << "the imported-material table did not survive — every submesh would render "
               "with the engine-default material in a packed build";

        // Resolve through the SAME accessor the renderer uses, per submesh, so the test
        // pins the mapping (submesh -> material index -> material), not just the table.
        for (u32 submesh = 0; submesh < 3; ++submesh)
        {
            u32 const expectedIndex = (submesh == 1) ? 1u : 0u;
            Ref<Material> const expected = m_Materials[expectedIndex];
            Ref<Material> const actual = unpacked->GetImportedMaterialForSubmesh(submesh);
            ASSERT_TRUE(actual) << "submesh " << submesh << " resolved to NO material";

            EXPECT_EQ(actual->GetName(), expected->GetName());
            EXPECT_EQ(actual->GetAlphaMode(), expected->GetAlphaMode());
            EXPECT_FLOAT_EQ(actual->GetAlphaCutoff(), expected->GetAlphaCutoff());
            EXPECT_EQ(actual->GetFlags(), expected->GetFlags());
            EXPECT_FLOAT_EQ(actual->GetMetallicFactor(), expected->GetMetallicFactor());
            EXPECT_FLOAT_EQ(actual->GetRoughnessFactor(), expected->GetRoughnessFactor());
            EXPECT_FLOAT_EQ(actual->GetNormalScale(), expected->GetNormalScale());
            EXPECT_FLOAT_EQ(actual->GetOcclusionStrength(), expected->GetOcclusionStrength());
            EXPECT_FLOAT_EQ(actual->GetThicknessFactor(), expected->GetThicknessFactor());
            for (int c = 0; c < 4; ++c)
            {
                EXPECT_FLOAT_EQ(actual->GetBaseColorFactor()[c], expected->GetBaseColorFactor()[c]);
                EXPECT_FLOAT_EQ(actual->GetEmissiveFactor()[c], expected->GetEmissiveFactor()[c]);
            }

            // Textures resolve back to the SAME asset (by handle), not to a copy and not
            // to a placeholder.
            auto const expectHandle = [](const Ref<Texture2D>& actualTex, const Ref<Texture2D>& expectedTex, const char* slot)
            {
                if (!expectedTex)
                {
                    EXPECT_FALSE(actualTex) << slot << " came back set although the source material had none";
                    return;
                }
                ASSERT_TRUE(actualTex) << slot << " was dropped by the round trip";
                EXPECT_EQ(static_cast<u64>(actualTex->GetHandle()), static_cast<u64>(expectedTex->GetHandle()))
                    << slot << " resolved to a different asset";
            };
            expectHandle(actual->GetAlbedoMap(), expected->GetAlbedoMap(), "AlbedoMap");
            expectHandle(actual->GetNormalMap(), expected->GetNormalMap(), "NormalMap");
            expectHandle(actual->GetMetallicRoughnessMap(), expected->GetMetallicRoughnessMap(), "MetallicRoughnessMap");
            expectHandle(actual->GetAOMap(), expected->GetAOMap(), "AOMap");
            expectHandle(actual->GetEmissiveMap(), expected->GetEmissiveMap(), "EmissiveMap");
            expectHandle(actual->GetThicknessMap(), expected->GetThicknessMap(), "ThicknessMap");
        }
    }

    fs::path m_TempDir;
    Ref<EditorAssetManager> m_AssetManager;
    Ref<Texture2D> m_Albedo0, m_Normal0, m_MR0, m_Albedo1, m_Thickness0;
    std::vector<Ref<Material>> m_Materials;
};

TEST_F(ImportedMaterialPackTest, EverySubmeshResolvesItsMaterialAfterThePackRoundTrip)
{
    OLO_ENSURE_GPU_OR_SKIP();

    BuildMaterials();
    Ref<MeshSource> source = MakeTwoMaterialMesh();
    source->SetImportedMaterials(m_Materials);
    ASSERT_TRUE(source->GetImportedMaterialForSubmesh(1));

    AssetHandle const handle = AssetManager::AddMemoryOnlyAsset(source);
    Ref<MeshSource> unpacked = PackRoundTrip(handle);
    ASSERT_TRUE(unpacked) << "DeserializeFromAssetPack returned null";

    ExpectMaterialsMatch(unpacked);
}

// A pack carried the absolute path of every loose map beside its handle, and a path is tried first: on
// the machine that built it, a packed game read the loose files and would have hidden a map missing from
// its pack (#2147).
TEST_F(ImportedMaterialPackTest, ThePackNamesNoFolderOfTheMachineThatCookedIt)
{
    OLO_ENSURE_GPU_OR_SKIP();
    const fs::path loose = m_TempDir / "Assets" / "loose-albedo.png";
    const std::array<u8, 4> pixel{ 200, 100, 50, 255 };
    ASSERT_NE(stbi_write_png(loose.string().c_str(), 1, 1, 4, pixel.data(), 4), 0);
    const auto texture = Texture2D::Create(loose.string(), true);
    ASSERT_TRUE(texture && texture->IsLoaded());
    AssetManager::AddMemoryOnlyAsset(texture);
    auto material = Material::CreatePBR("Loose", glm::vec3(1.0f));
    material->SetAlbedoMap(texture);
    auto source = MakeTwoMaterialMesh();
    source->SetImportedMaterials({ material, material });
    const auto described = ImportedMaterialCodec::Describe(source->GetImportedMaterials());
    ASSERT_FALSE(described[0].Albedo.Path.empty()) << "the case needs a texture with a path";

    const Ref<MeshSource> unpacked = PackRoundTrip(AssetManager::AddMemoryOnlyAsset(source));
    ASSERT_TRUE(unpacked);
    std::ifstream input(m_TempDir / "mesh.pack", std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    ASSERT_FALSE(bytes.empty());
    EXPECT_EQ(bytes.find(described[0].Albedo.Path), std::string::npos) << described[0].Albedo.Path;
    EXPECT_EQ(bytes.find("loose-albedo.png"), std::string::npos);

    const Ref<Material> packed = unpacked->GetImportedMaterialForSubmesh(0);
    ASSERT_TRUE(packed);
    EXPECT_EQ(packed->GetAlbedoMap().Raw(), texture.Raw()) << "found by its handle, not loaded again from the file";
}

// A sheet of a shared library was decoded and uploaded once for every model that names it (#2147).
TEST_F(ImportedMaterialPackTest, ModelsThatNameOneFileShareItsTexture)
{
    OLO_ENSURE_GPU_OR_SKIP();
    const std::string file = (m_TempDir / "Assets" / "sheet.png").string();
    const std::array<u8, 16> pixels{ 10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110, 120, 255 };
    ASSERT_NE(stbi_write_png(file.c_str(), 1, 1, 4, pixels.data(), 4), 0);

    using namespace ImportedMaterialCodec;
    MaterialDesc desc;
    desc.Name = "Sheet";
    desc.Albedo.Path = file;
    desc.Albedo.SRGB = true;
    const std::vector<u8> blob = Encode({ desc });
    std::vector<Ref<Material>> first, second;
    ASSERT_TRUE(DecodeMaterials(blob, first));
    ASSERT_TRUE(DecodeMaterials(blob, second));
    ASSERT_TRUE(first[0]->GetAlbedoMap() && second[0]->GetAlbedoMap());
    EXPECT_EQ(first[0]->GetAlbedoMap().Raw(), second[0]->GetAlbedoMap().Raw());

    // The same file read as data is another texture.
    const Ref<Texture2D> linear = Texture2D::CreateShared(file, false);
    ASSERT_TRUE(linear);
    EXPECT_NE(linear.Raw(), first[0]->GetAlbedoMap().Raw());

    // An edited file is loaded anew, although the old texture is still held.
    ASSERT_NE(stbi_write_png(file.c_str(), 2, 2, 4, pixels.data(), 8), 0);
    const Ref<Texture2D> edited = Texture2D::CreateShared(file, true);
    ASSERT_TRUE(edited);
    EXPECT_NE(edited.Raw(), first[0]->GetAlbedoMap().Raw());
    EXPECT_EQ(edited->GetWidth(), 2u);

    Texture2D::ForgetShared();
    const Ref<Texture2D> afterShutdown = Texture2D::CreateShared(file, true);
    ASSERT_TRUE(afterShutdown);
    EXPECT_NE(afterShutdown.Raw(), edited.Raw());
}

TEST_F(ImportedMaterialPackTest, ColdRuntimeMeshLoadResolvesItsPackedTexture)
{
    OLO_ENSURE_GPU_OR_SKIP();
    const std::string textureIdentity = "Assets/cold-runtime-albedo.png";
    const auto texturePath = m_TempDir / textureIdentity;
    const std::array<u8, 4> expectedPixels{ 255, 128, 64, 255 };
    ASSERT_NE(stbi_write_png(texturePath.string().c_str(), 1, 1, 4, expectedPixels.data(), 4), 0);
    // Material realization must go through the packed handle, not its direct-path
    // shortcut. The raw texture record can still resolve its project-relative file.
    ASSERT_FALSE(fs::exists(textureIdentity));
    const auto texture = Texture2D::Create(texturePath.string(), true, textureIdentity);
    ASSERT_TRUE(texture);
    ASSERT_TRUE(texture->IsLoaded());
    ASSERT_EQ(fs::weakly_canonical(Texture2D::ResolveStoredSourcePath(textureIdentity)),
              fs::weakly_canonical(texturePath));
    AssetManager::AddMemoryOnlyAsset(texture);
    auto material = Material::CreatePBR("PackedAlbedo", glm::vec3(1.0f));
    material->SetAlbedoMap(texture);
    auto source = MakeTwoMaterialMesh();
    source->SetImportedMaterials({ material, material });
    const AssetHandle meshHandle = AssetManager::AddMemoryOnlyAsset(source);

    // Production record writers, without unrelated pack-builder dependencies.
    const auto serialize = [&](const AssetSerializer& serializer, AssetHandle handle)
    {
        const auto path = m_TempDir / "record.bin";
        AssetSerializationInfo info{};
        {
            FileStreamWriter writer(path);
            EXPECT_TRUE(serializer.SerializeToAssetPack(handle, writer, info));
        }
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto packPath = m_TempDir / "cold.olopack";
    OloEngine::Tests::WritePack(packPath, {
                                              { meshHandle, AssetType::MeshSource, serialize(MeshSourceSerializer{}, meshHandle) },
                                              { texture->GetHandle(), AssetType::Texture2D, serialize(TextureSerializer{}, texture->GetHandle()) },
                                          });

    struct RestoreManager
    {
        Ref<AssetManagerBase> Previous = Project::GetAssetManager();
        ~RestoreManager()
        {
            Project::SetAssetManager(Previous);
        }
    } restore;
    // Warm loading is the control: it masked the nested importer lock in earlier
    // serializer tests. The cold case must resolve the texture from inside the mesh.
    for (const bool preload : { true, false })
    {
        SCOPED_TRACE(preload ? "warm texture" : "cold texture");
        auto runtime = Ref<RuntimeAssetManager>::Create(false);
        ASSERT_TRUE(runtime->LoadAssetPack(packPath));
        Project::SetAssetManager(runtime);
        ASSERT_TRUE(runtime->GetLoadedAssets().empty());
        if (preload)
            ASSERT_TRUE(runtime->GetAsset(texture->GetHandle()));
        const auto loaded = runtime->GetAsset(meshHandle).As<MeshSource>();
        ASSERT_TRUE(loaded);
        const auto loadedMaterial = loaded->GetImportedMaterialForSubmesh(0);
        ASSERT_TRUE(loadedMaterial);
        const auto loadedTexture = loadedMaterial->GetAlbedoMap();
        ASSERT_TRUE(loadedTexture);
        EXPECT_EQ(loadedTexture->GetHandle(), texture->GetHandle());
        EXPECT_NE(loadedTexture.Raw(), texture.Raw());
        EXPECT_EQ(runtime->GetLoadedAssets().size(), 2u);
        std::array<u8, 4> pixels{};
        glGetTextureImage(loadedTexture->GetRendererID(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                          static_cast<GLsizei>(pixels.size()), pixels.data());
        EXPECT_EQ(pixels, expectedPixels);
    }
}

// Issue #1462, the Sponza path: a MeshSource's IMPORTED materials tell the pack
// cook each texture's colour space by slot, whatever the texture's own spec says.
// The albedo maps here are registered linear (the asset system's filename guess
// for a hash-named file); the pack build must still ask for sRGB for them.
TEST_F(ImportedMaterialPackTest, ThePackCookTakesEachTexturesColourSpaceFromItsImportedSlot)
{
    OLO_ENSURE_GPU_OR_SKIP();

    BuildMaterials();
    m_Materials[1]->SetAlbedoMap(MakeRegisteredTexture(0xFF00FF00u, /*srgb=*/false));
    Ref<MeshSource> source = MakeTwoMaterialMesh();
    source->SetImportedMaterials(m_Materials);
    const AssetHandle meshHandle = AssetManager::AddMemoryOnlyAsset(source);

    const std::unordered_map<AssetHandle, Ref<Asset>> packed = { { meshHandle, source } };
    const auto intents = AssetPackBuilder::CollectTextureColorSpaceIntents(packed);

    const auto intentFor = [&intents](const Ref<Texture2D>& texture) -> std::optional<bool>
    {
        if (const auto it = intents.find(texture->GetHandle()); it != intents.end())
            return it->second;
        return std::nullopt;
    };
    ASSERT_EQ(intentFor(m_Materials[1]->GetAlbedoMap()), std::optional<bool>(true))
        << "a base-colour map registered LINEAR must be cooked sRGB because of its slot";
    EXPECT_EQ(intentFor(m_Albedo0), std::optional<bool>(true));
    EXPECT_EQ(intentFor(m_Normal0), std::optional<bool>(false)) << "a normal map is linear data";
    EXPECT_EQ(intentFor(m_MR0), std::optional<bool>(false)) << "a metallic-roughness map is linear data";
    EXPECT_EQ(intentFor(m_Thickness0), std::optional<bool>(false))
        << "a thickness map is linear data; cooked sRGB it would bend every measured thickness";
}

TEST_F(ImportedMaterialPackTest, EverySubmeshResolvesItsMaterialAfterTheOMeshRoundTrip)
{
    OLO_ENSURE_GPU_OR_SKIP();

    BuildMaterials();
    Ref<MeshSource> source = MakeTwoMaterialMesh();
    source->SetImportedMaterials(m_Materials);

    const fs::path cachePath = m_TempDir / "mesh.omesh";
    ASSERT_TRUE(MeshBinarySerializer::Write(cachePath, *source, /*sourceTimestamp=*/4242));

    Ref<MeshSource> loaded = MeshBinarySerializer::Read(cachePath);
    ASSERT_TRUE(loaded) << "MeshBinarySerializer::Read returned null";

    ExpectMaterialsMatch(loaded);
}

// ─────────────────────────────────────────────────────────────────────────────
// The editor's warm-cache path, end to end, on a REAL textured glTF.
//
// Model::LoadModel used to re-import the source file through Assimp on every warm load
// purely to rebuild materials. That re-import is now conditional on the cache not having
// them — which is only safe if materials genuinely survive the .omesh. This test is the
// proof: import cold (writes the cache), then import again warm (reads it), and require
// the same materials, textures included. If the round trip were lossy, the second Model
// would come back with no/blank materials and the editor would quietly render grey.
// ─────────────────────────────────────────────────────────────────────────────

TEST(ImportedMaterialWarmCacheTest, WarmCacheLoadKeepsTheMaterialsWithoutReimporting)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path modelPath = fs::path{ OLO_TEST_EDITOR_ROOT } / "assets/models/DeccerCubes/SM_Deccer_Cubes_Textured.gltf";
    ASSERT_TRUE(fs::exists(modelPath)) << "fixture missing: " << modelPath.string();

    // Force a cold import so the cache is written by THIS build's serializer.
    MeshCache::InvalidateCache(modelPath);
    ASSERT_FALSE(MeshCache::IsMeshCacheValid(modelPath));

    Model cold{ modelPath.string() };
    ASSERT_GT(cold.GetMeshes().size(), 0u);
    const auto& coldMaterials = cold.GetMaterials();
    ASSERT_FALSE(coldMaterials.empty()) << "the cold import produced no materials at all";
    ASSERT_TRUE(MeshCache::IsMeshCacheValid(modelPath)) << "the cold import did not write a cache";

    // Now the warm path: geometry AND materials come from the .omesh.
    Model warm{ modelPath.string() };
    const auto& warmMaterials = warm.GetMaterials();

    ASSERT_EQ(warmMaterials.size(), coldMaterials.size())
        << "the warm load lost materials — every submesh would fall back to the default";

    bool sawAnyTexture = false;
    for (sizet i = 0; i < coldMaterials.size(); ++i)
    {
        ASSERT_TRUE(coldMaterials[i] && warmMaterials[i]) << "material " << i << " is null";
        EXPECT_EQ(warmMaterials[i]->GetName(), coldMaterials[i]->GetName());
        EXPECT_EQ(warmMaterials[i]->GetAlphaMode(), coldMaterials[i]->GetAlphaMode());
        EXPECT_FLOAT_EQ(warmMaterials[i]->GetMetallicFactor(), coldMaterials[i]->GetMetallicFactor());
        EXPECT_FLOAT_EQ(warmMaterials[i]->GetRoughnessFactor(), coldMaterials[i]->GetRoughnessFactor());
        for (int c = 0; c < 4; ++c)
        {
            EXPECT_FLOAT_EQ(warmMaterials[i]->GetBaseColorFactor()[c], coldMaterials[i]->GetBaseColorFactor()[c]);
        }

        // The textures are the whole point: this variant ships albedo maps, and they must
        // come back on the warm path too (resolved from the source path the table carries,
        // since a loose model file's textures are not registered assets).
        if (coldMaterials[i]->GetAlbedoMap())
        {
            sawAnyTexture = true;
            EXPECT_TRUE(warmMaterials[i]->GetAlbedoMap())
                << "material '" << coldMaterials[i]->GetName().ToView() << "' lost its albedo texture on the warm load";
        }
    }
    EXPECT_TRUE(sawAnyTexture) << "fixture no longer ships albedo textures — this test proves nothing";
}

// ─────────────────────────────────────────────────────────────────────────────
// TWO IMPORTERS, ONE CACHE — the blind spot that let a visual regression through
// a 4623-green suite (issue #629).
//
// The same model is reachable two ways, and they SHARE one .omesh keyed by source path:
//   * MeshSourceSerializer::TryLoadData  — the asset/handle importer (VirtualMeshComponent,
//     MeshComponent). Opens the model by an ABSOLUTE path.
//   * Model{path}                        — the classic ModelComponent path. Opens it by
//     whatever path the caller had, typically RELATIVE.
//
// Whichever runs first WRITES the cache the other one then READS. Before the fix, the
// texture references in that cache depended on which importer wrote it: the absolute-path
// importer resolved each texture to a registry AssetHandle, and a warm load then re-fetched
// it through the AssetManager — whose TextureSerializer decides colour space from the FILE
// NAME (IsLikelyColorTextureByName). A hash-named albedo (Sponza's "466164707995436622.jpg")
// is not recognised as colour, so it came back LINEAR instead of sRGB — and any file the
// asset path failed to load came back NULL, which makes an alpha-masked material discard the
// whole submesh (it disappears) and an opaque one shade black.
//
// So: import cold through the MeshSource importer, warm-load through Model, and require the
// materials to be IDENTICAL to a fresh Model import. The texture name here is deliberately
// hash-like — that is precisely what defeats the filename heuristic.
// ─────────────────────────────────────────────────────────────────────────────

// ─────────────────────────────────────────────────────────────────────────────
// THE OTHER ORDER: Model writes the cache, the MeshSource importer reads it.
//
// The bug was symmetrical — "one cache, two texture identities, decided by scene-open
// order" — but only ONE of the two orders was pinned (MeshSource writes -> Model reads,
// below). This is the other half: the classic Model importer cold-imports and writes the
// .omesh, and the MESHSOURCE importer (the path a VirtualMeshComponent / the asset system
// takes) then warm-loads it. Its materials must be identical to a fresh import too — a
// warm load that resolved the albedo through the AssetManager's filename-based colour-space
// guess would get a LINEAR albedo for a hash-named texture, and an alpha-masked material
// whose albedo failed to load discards the whole submesh.
// ─────────────────────────────────────────────────────────────────────────────

TEST_F(ImportedMaterialPackTest, MeshSourceImporterWarmLoadOfAModelWrittenCacheKeepsTheTextureIdentity)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const std::string textureName = "466164707995436622.png"; // hash-named: defeats the filename heuristic
    {
        const u32 pixels[4] = { 0xFF0000FFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFF0000FFu };
        ASSERT_NE(::stbi_write_png((assets / textureName).string().c_str(), 2, 2, 4, pixels, 2 * 4), 0);
    }
    {
        std::ofstream mtl(assets / "cube.mtl");
        mtl << "newmtl Painted\nKd 1.0 1.0 1.0\nmap_Kd " << textureName << "\n";
    }
    {
        std::ofstream obj(assets / "cube.obj");
        obj << "mtllib cube.mtl\n"
               "usemtl Painted\n"
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
               "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
               "vn 0 0 1\n"
               "f 1/1/1 2/2/1 3/3/1\n"
               "f 1/1/1 3/3/1 4/4/1\n";
    }

    const fs::path modelPath = assets / "cube.obj";
    const AssetHandle textureHandle = m_AssetManager->ImportAsset(assets / textureName);
    const AssetHandle meshHandle = m_AssetManager->ImportAsset(modelPath);
    ASSERT_NE(static_cast<u64>(textureHandle), 0ULL);
    ASSERT_NE(static_cast<u64>(meshHandle), 0ULL);

    // ── Control: a fresh MeshSource import with no cache in play (ground truth) ──
    const auto meshSourceImport = [&]() -> Ref<MeshSource>
    {
        AssetMetadata metadata;
        metadata.Handle = meshHandle;
        metadata.FilePath = m_AssetManager->GetRelativePath(modelPath);
        metadata.Type = AssetType::MeshSource;

        MeshSourceSerializer serializer;
        Ref<Asset> asset;
        EXPECT_TRUE(serializer.TryLoadData(metadata, asset));
        return asset.As<MeshSource>();
    };

    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
    Ref<MeshSource> const cold = meshSourceImport();
    ASSERT_TRUE(cold);
    ASSERT_FALSE(cold->GetImportedMaterials().empty()) << "the fresh MeshSource import carries no materials";
    Ref<Material> const expected = cold->GetImportedMaterials()[0];
    ASSERT_TRUE(expected);
    ASSERT_TRUE(expected->GetAlbedoMap()) << "fixture is wrong: the fresh import has no albedo map";
    ASSERT_TRUE(expected->GetAlbedoMap()->GetSpecification().SRGB)
        << "fixture is wrong: an OBJ map_Kd is a COLOUR texture, so the importer must load it as sRGB";

    // ── Now let the MODEL importer write the cache (the reverse of the test below) ──
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
    {
        Model writer{ modelPath.string() };
        ASSERT_FALSE(writer.GetMaterials().empty());
    }
    ASSERT_TRUE(MeshCache::IsMeshCacheValid(modelPath, "static_uvflip_v1"))
        << "the Model importer did not write the cache the MeshSource importer will read — the warm half of this "
           "test would be vacuous";

    // ── The MeshSource importer WARM-loads it. It must be identical to the control. ──
    Ref<MeshSource> const warm = meshSourceImport();
    ASSERT_TRUE(warm);
    ASSERT_FALSE(warm->GetImportedMaterials().empty())
        << "the warm MeshSource load lost the imported materials entirely — every submesh would render with the "
           "flat engine-default material";
    Ref<Material> const actual = warm->GetImportedMaterials()[0];
    ASSERT_TRUE(actual);

    Ref<Texture2D> const albedo = actual->GetAlbedoMap();
    ASSERT_TRUE(albedo) << "the warm MeshSource load lost the albedo texture. On an alpha-masked material a null "
                           "albedo fails the cutoff and the submesh VANISHES; on an opaque one it shades black.";
    EXPECT_TRUE(albedo->GetSpecification().SRGB)
        << "the warm load resolved the albedo through the AssetManager, whose colour-space guess is FILENAME-based "
           "and cannot recognise a hash-named texture — so it came back LINEAR. It must be realized from the source "
           "file with the sRGB intent the IMPORTER recorded for that material slot. This is the same bug as the "
           "other importer order, and it was unpinned: which importer opens the mesh first is a function of scene "
           "content, so half the fix being right is a 50/50 coin flip in a real project.";
    EXPECT_EQ(albedo->GetWidth(), expected->GetAlbedoMap()->GetWidth());
    EXPECT_EQ(actual->GetAlphaMode(), expected->GetAlphaMode());
    for (int c = 0; c < 4; ++c)
    {
        EXPECT_FLOAT_EQ(actual->GetBaseColorFactor()[c], expected->GetBaseColorFactor()[c]);
    }
}

TEST_F(ImportedMaterialPackTest, WarmLoadIsIdenticalNoMatterWhichImporterWroteTheCache)
{
    OLO_ENSURE_GPU_OR_SKIP();

    // ── Author a tiny textured OBJ inside the project, with a HASH-NAMED albedo ──
    const fs::path assets = m_TempDir / "Assets";
    const std::string textureName = "466164707995436622.png"; // no "albedo"/"diffuse" in the name
    {
        // A 2x2 red/white texture. Content is irrelevant; the NAME is the point.
        const u32 pixels[4] = { 0xFF0000FFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFF0000FFu };
        ASSERT_NE(::stbi_write_png((assets / textureName).string().c_str(), 2, 2, 4, pixels, 2 * 4), 0)
            << "failed to author the fixture texture";
    }
    {
        std::ofstream mtl(assets / "cube.mtl");
        mtl << "newmtl Painted\n"
               "Kd 1.0 1.0 1.0\n"
               "map_Kd "
            << textureName << "\n";
    }
    {
        std::ofstream obj(assets / "cube.obj");
        obj << "mtllib cube.mtl\n"
               "usemtl Painted\n"
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
               "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
               "vn 0 0 1\n"
               "f 1/1/1 2/2/1 3/3/1\n"
               "f 1/1/1 3/3/1 4/4/1\n";
    }

    const fs::path modelPath = assets / "cube.obj";
    ASSERT_TRUE(fs::exists(modelPath));

    // Register BOTH in the asset registry — this is what gives the texture a handle, and it
    // is exactly the state a real project is in (Sponza's textures are all registered).
    const AssetHandle textureHandle = m_AssetManager->ImportAsset(assets / textureName);
    const AssetHandle meshHandle = m_AssetManager->ImportAsset(modelPath);
    ASSERT_NE(static_cast<u64>(textureHandle), 0ULL);
    ASSERT_NE(static_cast<u64>(meshHandle), 0ULL);

    // ── Control: what a FRESH import produces (this is ground truth) ──
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
    Ref<Material> expected;
    {
        Model cold{ modelPath.string() };
        ASSERT_FALSE(cold.GetMaterials().empty());
        expected = cold.GetMaterials()[0];
        ASSERT_TRUE(expected->GetAlbedoMap()) << "fixture is wrong: the fresh import has no albedo map";
        ASSERT_TRUE(expected->GetAlbedoMap()->GetSpecification().SRGB)
            << "fixture is wrong: an OBJ map_Kd is a COLOUR texture, so the importer must load it as sRGB";
    }

    // ── Now let the MESHSOURCE importer (absolute path -> handles) write the cache ──
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
    {
        AssetMetadata metadata;
        metadata.Handle = meshHandle;
        metadata.FilePath = m_AssetManager->GetRelativePath(modelPath);
        metadata.Type = AssetType::MeshSource;

        MeshSourceSerializer serializer;
        Ref<Asset> asset;
        ASSERT_TRUE(serializer.TryLoadData(metadata, asset)) << "the MeshSource importer failed to cold-import";
        ASSERT_TRUE(asset.As<MeshSource>());
    }
    ASSERT_TRUE(MeshCache::IsMeshCacheValid(modelPath, "static_uvflip_v1"))
        << "the MeshSource importer did not write the cache the classic path will read";

    // ── The classic path now WARM-loads that cache. It must be identical to the control. ──
    Model warm{ modelPath.string() };
    ASSERT_EQ(warm.GetMaterials().size(), 1u);
    Ref<Material> actual = warm.GetMaterials()[0];
    ASSERT_TRUE(actual);

    Ref<Texture2D> albedo = actual->GetAlbedoMap();
    ASSERT_TRUE(albedo)
        << "the warm load lost the albedo texture. An alpha-masked material would now discard "
           "the whole submesh and it would VANISH from the frame.";
    EXPECT_TRUE(albedo->GetSpecification().SRGB)
        << "the warm load resolved the albedo through the AssetManager, whose colour-space guess "
           "is filename-based and cannot recognise a hash-named texture — so it came back LINEAR. "
           "It must be resolved with the colour space the IMPORTER recorded for that material slot.";
    EXPECT_EQ(albedo->GetWidth(), expected->GetAlbedoMap()->GetWidth());
    EXPECT_EQ(actual->GetAlphaMode(), expected->GetAlphaMode());
    for (int c = 0; c < 4; ++c)
    {
        EXPECT_FLOAT_EQ(actual->GetBaseColorFactor()[c], expected->GetBaseColorFactor()[c]);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// The codec's own wire format. No GPU, no asset manager: descriptors in,
// descriptors out — the layer both containers embed verbatim.
// ─────────────────────────────────────────────────────────────────────────────

TEST(ImportedMaterialCodecTest, EveryFieldSurvivesTheWireFormat)
{
    using namespace ImportedMaterialCodec;

    MaterialDesc masked;
    masked.Name = "Foliage";
    masked.Flags = std::to_underlying(MaterialFlag::DepthTest) | std::to_underlying(MaterialFlag::TwoSided);
    masked.AlphaMode = static_cast<i32>(AlphaMode::Mask);
    masked.AlphaCutoff = 0.37f;
    masked.BaseColorFactor = glm::vec4(0.2f, 0.9f, 0.3f, 1.0f);
    masked.EmissiveFactor = glm::vec4(0.05f, 0.0f, 0.1f, 1.0f);
    masked.MetallicFactor = 0.125f;
    masked.RoughnessFactor = 0.875f;
    masked.NormalScale = 0.5f;
    masked.OcclusionStrength = 0.25f;
    masked.EnableIBL = true;
    // Physical glTF material extensions (issue #970).
    masked.TransmissionFactor = 0.75f;
    masked.IOR = 1.62f;
    masked.ThicknessFactor = 0.4f;
    masked.AttenuationColor = glm::vec3(0.85f, 0.35f, 0.15f);
    masked.AttenuationDistance = 1.25f;
    masked.Albedo = TextureRef{ AssetHandle(0x1234ULL), "Assets/leaf_albedo.png", true };
    masked.Normal = TextureRef{ AssetHandle(0x5678ULL), "Assets/leaf_normal.png", false };
    masked.MetallicRoughness = TextureRef{ AssetHandle(0), "Assets/leaf_mr.png", false };
    masked.Thickness = TextureRef{ AssetHandle(0x9ABCULL), "Assets/leaf_thickness.png", false };

    MaterialDesc absent;
    absent.Present = false; // a null entry in the source vector

    std::vector<u8> const blob = Encode({ masked, absent });
    ASSERT_FALSE(blob.empty());

    std::vector<MaterialDesc> decoded;
    ASSERT_TRUE(Decode(blob, decoded));
    ASSERT_EQ(decoded.size(), 2u);

    const auto& d = decoded[0];
    EXPECT_TRUE(d.Present);
    EXPECT_EQ(d.Name, masked.Name);
    EXPECT_EQ(d.Flags, masked.Flags);
    EXPECT_EQ(d.AlphaMode, masked.AlphaMode);
    EXPECT_FLOAT_EQ(d.AlphaCutoff, masked.AlphaCutoff);
    EXPECT_FLOAT_EQ(d.MetallicFactor, masked.MetallicFactor);
    EXPECT_FLOAT_EQ(d.RoughnessFactor, masked.RoughnessFactor);
    EXPECT_FLOAT_EQ(d.NormalScale, masked.NormalScale);
    EXPECT_FLOAT_EQ(d.OcclusionStrength, masked.OcclusionStrength);
    EXPECT_TRUE(d.EnableIBL);
    EXPECT_FLOAT_EQ(d.TransmissionFactor, masked.TransmissionFactor);
    EXPECT_FLOAT_EQ(d.IOR, masked.IOR);
    EXPECT_FLOAT_EQ(d.ThicknessFactor, masked.ThicknessFactor);
    EXPECT_FLOAT_EQ(d.AttenuationDistance, masked.AttenuationDistance);
    for (int c = 0; c < 3; ++c)
        EXPECT_FLOAT_EQ(d.AttenuationColor[c], masked.AttenuationColor[c]);
    for (int c = 0; c < 4; ++c)
    {
        EXPECT_FLOAT_EQ(d.BaseColorFactor[c], masked.BaseColorFactor[c]);
        EXPECT_FLOAT_EQ(d.EmissiveFactor[c], masked.EmissiveFactor[c]);
    }
    EXPECT_EQ(static_cast<u64>(d.Albedo.Handle), 0x1234ULL);
    EXPECT_EQ(d.Albedo.Path, "Assets/leaf_albedo.png");
    EXPECT_TRUE(d.Albedo.SRGB);
    EXPECT_EQ(static_cast<u64>(d.Normal.Handle), 0x5678ULL);
    EXPECT_FALSE(d.Normal.SRGB);
    EXPECT_EQ(static_cast<u64>(d.MetallicRoughness.Handle), 0ULL);
    EXPECT_EQ(d.MetallicRoughness.Path, "Assets/leaf_mr.png");
    EXPECT_TRUE(d.AO.IsEmpty());
    EXPECT_TRUE(d.Emissive.IsEmpty());
    EXPECT_EQ(static_cast<u64>(d.Thickness.Handle), 0x9ABCULL);
    EXPECT_EQ(d.Thickness.Path, "Assets/leaf_thickness.png");
    EXPECT_FALSE(d.Thickness.SRGB);

    // The null slot stays a null slot — Submesh::m_MaterialIndex addresses this table
    // positionally, so compacting it away would silently shift every later material.
    EXPECT_FALSE(decoded[1].Present);
}

// A blob stamped with any version other than CurrentVersion is REJECTED, not
// migrated (#1499): the codec keeps no reader for an older record layout, so
// the only safe answer to an older .omesh cache or asset pack is "re-import".
// Decoding it with the current field order would read the old Phong type field
// as the flags and shift every later field by four bytes.
//
// The positive control decodes the SAME bytes before the stamp, so a rejection
// here can only come from the version check.
TEST(ImportedMaterialCodecTest, ABlobFromThePreviousVersionIsRejected)
{
    using namespace ImportedMaterialCodec;

    MaterialDesc desc;
    desc.Name = "OlderCacheEntry";
    desc.MetallicFactor = 0.25f;

    std::vector<u8> blob = Encode({ desc });
    ASSERT_GT(blob.size(), 12u);

    std::vector<MaterialDesc> decoded;
    ASSERT_TRUE(Decode(blob, decoded)) << "positive control: the current-version blob must decode";
    ASSERT_EQ(decoded.size(), 1u);

    // Header is magic(u32) + version(u32) + count(u32); stamp CurrentVersion - 1.
    constexpr sizet kVersionOffset = sizeof(u32);
    const u32 previous = CurrentVersion - 1u;
    std::memcpy(blob.data() + kVersionOffset, &previous, sizeof(previous));

    EXPECT_FALSE(Decode(blob, decoded)) << "a blob from version " << previous << " must be rejected";
    EXPECT_TRUE(decoded.empty()) << "a rejected blob must not leave partially decoded materials behind";
}

// The Material -> desc -> wire -> desc -> Material loop, which is what the
// .omesh cache and the asset pack actually run.
TEST(ImportedMaterialCodecTest, PhysicalMaterialSurvivesDescribeAndRealize)
{
    using namespace ImportedMaterialCodec;

    auto source = Material::CreatePBR("VolumeGlass", glm::vec3(1.0f), 0.0f, 0.1f);
    ASSERT_TRUE(source);
    source->SetTransmissionFactor(0.85f);
    source->SetIOR(1.55f);
    source->SetThicknessFactor(0.6f);
    source->SetAttenuationColor(glm::vec3(0.7f, 0.3f, 0.1f));
    source->SetAttenuationDistance(1.5f);

    std::vector<u8> const blob = EncodeMaterials({ source });
    ASSERT_FALSE(blob.empty());

    std::vector<Ref<Material>> restored;
    ASSERT_TRUE(DecodeMaterials(blob, restored));
    ASSERT_EQ(restored.size(), 1u);
    ASSERT_TRUE(restored[0]);

    const Material& m = *restored[0];
    EXPECT_FLOAT_EQ(m.GetTransmissionFactor(), 0.85f);
    EXPECT_FLOAT_EQ(m.GetIOR(), 1.55f);
    EXPECT_FLOAT_EQ(m.GetThicknessFactor(), 0.6f);
    EXPECT_FLOAT_EQ(m.GetAttenuationDistance(), 1.5f);
    EXPECT_FLOAT_EQ(m.GetAttenuationColor().r, 0.7f);
    EXPECT_FLOAT_EQ(m.GetAttenuationColor().g, 0.3f);
    EXPECT_FLOAT_EQ(m.GetAttenuationColor().b, 0.1f);
    EXPECT_TRUE(m.IsTransmissive());
    EXPECT_TRUE(m.HasVolume());
}

// A model from the warm mesh cache reached a texture constructor in a program without a graphics device
// and crashed there; the importer itself already leaves the maps out (#1930, #2147).
TEST(ImportedMaterialCodecTest, WithoutADeviceAMaterialKeepsItsFactorsAndHasNoMaps)
{
    if (RenderCommand::IsDeviceAvailable())
        GTEST_SKIP() << "an earlier case of this process brought a graphics device up";
    using namespace ImportedMaterialCodec;
    const fs::path file = OloEngine::Tests::TempDir() / "headless-albedo.png";
    const std::array<u8, 4> pixel{ 255, 255, 255, 255 };
    ASSERT_NE(stbi_write_png(file.string().c_str(), 1, 1, 4, pixel.data(), 4), 0);
    MaterialDesc desc;
    desc.Name = "Headless";
    desc.RoughnessFactor = 0.35f;
    desc.Albedo.Path = file.string();
    desc.Normal.Handle = AssetHandle(0x1234);

    std::vector<Ref<Material>> restored;
    ASSERT_TRUE(DecodeMaterials(Encode({ desc }), restored));
    ASSERT_EQ(restored.size(), 1u);
    ASSERT_TRUE(restored[0]);
    EXPECT_FLOAT_EQ(restored[0]->GetRoughnessFactor(), 0.35f);
    EXPECT_FALSE(restored[0]->GetAlbedoMap());
    EXPECT_FALSE(restored[0]->GetNormalMap());
}

// A CLEAR material -- transmissive but with no absorption -- must round-trip
// its INFINITE attenuation distance. This is the case a naive
// "reject every non-finite float" sanitizer breaks: it would turn +inf into a
// finite default and tint glass that the author made colourless.
TEST(ImportedMaterialCodecTest, AnInfiniteAttenuationDistanceSurvivesTheWireFormat)
{
    using namespace ImportedMaterialCodec;

    auto source = Material::CreatePBR("ClearGlass", glm::vec3(1.0f), 0.0f, 0.0f);
    ASSERT_TRUE(source);
    source->SetTransmissionFactor(1.0f);
    ASSERT_TRUE(std::isinf(source->GetAttenuationDistance()));

    std::vector<Ref<Material>> restored;
    ASSERT_TRUE(DecodeMaterials(EncodeMaterials({ source }), restored));
    ASSERT_EQ(restored.size(), 1u);
    ASSERT_TRUE(restored[0]);

    EXPECT_TRUE(std::isinf(restored[0]->GetAttenuationDistance()));
    const glm::vec3 sigma = restored[0]->GetAttenuationSigma();
    EXPECT_FLOAT_EQ(sigma.r, 0.0f);
    EXPECT_FLOAT_EQ(sigma.g, 0.0f);
    EXPECT_FLOAT_EQ(sigma.b, 0.0f);
}

TEST(ImportedMaterialCodecTest, GarbageBlobIsRejectedInsteadOfMisparsed)
{
    using namespace ImportedMaterialCodec;

    std::vector<MaterialDesc> decoded;

    // Empty is "no materials", not an error.
    EXPECT_TRUE(Decode({}, decoded));
    EXPECT_TRUE(decoded.empty());

    // Bad magic.
    std::vector<u8> const garbage(64, 0xAB);
    EXPECT_FALSE(Decode(garbage, decoded));

    // Truncated: a valid header that promises a material the bytes don't contain.
    MaterialDesc desc;
    desc.Name = "Truncated";
    std::vector<u8> blob = Encode({ desc });
    ASSERT_GT(blob.size(), 16u);
    blob.resize(16);
    EXPECT_FALSE(Decode(blob, decoded));
}

// ═════════════════════════════════════════════════════════════════════════════
// EMBEDDED textures (the KNOWN GAP the codec header used to document)
//
// A texture EMBEDDED in a glTF/GLB/FBX — a base64 data URI, or a binary chunk — has
// no file on disk and no AssetHandle. Model decoded it straight into a GPU texture
// and nothing else, so ImportedMaterialCodec (which references textures BY HANDLE,
// with a source-path fallback) had nothing to write down: DescribeTexture produced an
// EMPTY TextureRef and RealizeTexture skipped the slot without even a warning.
//
// The consequence was not subtle. Cold-import a GLB and it renders correctly; reopen
// the editor (warm .omesh load) and the material comes back with its factors and NO
// MAPS, and a shipped/packed build loses the textures of every model that embeds them
// — which is most GLB files in the wild.
//
// The fix is upstream of the codec: Model now COOKS an embedded texture into a real
// .png asset under <AssetDir>/cache/embedded/ at import time and ImportAsset()s it, so
// it gains a stable path AND a registry handle like any other texture — after which
// both containers already worked, with zero codec changes.
//
// These tests author a glTF whose ONLY albedo is a base64 data URI (no texture file
// exists anywhere on disk) and drive it through both containers, comparing the actual
// GPU PIXELS — not merely "non-null" — against the cold import.
// ═════════════════════════════════════════════════════════════════════════════

namespace
{
    std::string Base64Encode(const u8* data, sizet size)
    {
        static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((size + 2) / 3) * 4);
        for (sizet i = 0; i < size; i += 3)
        {
            const u32 b0 = data[i];
            const u32 b1 = (i + 1 < size) ? data[i + 1] : 0u;
            const u32 b2 = (i + 2 < size) ? data[i + 2] : 0u;
            const u32 triple = (b0 << 16) | (b1 << 8) | b2;

            out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
            out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
            out.push_back((i + 1 < size) ? kAlphabet[(triple >> 6) & 0x3F] : '=');
            out.push_back((i + 2 < size) ? kAlphabet[triple & 0x3F] : '=');
        }
        return out;
    }

    // The 4x4 albedo the fixture embeds. Deliberately NOT uniform: a test that compared
    // two all-black textures would pass while proving nothing, so every assertion below
    // also checks the readback actually varies.
    std::vector<u32> EmbeddedAlbedoPixels()
    {
        return {
            0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu,
            0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu,
            0xFF00FFFFu, 0xFFFF00FFu, 0xFFFFFF00u, 0xFF000000u,
            0xFF203040u, 0xFF506070u, 0xFF8090A0u, 0xFFB0C0D0u
        };
    }

    // Author a minimal glTF 2.0 whose geometry AND albedo are both base64 data URIs, so
    // NOTHING but the .gltf file exists on disk. This is the "embedded texture" case the
    // codec header called out; a GLB binary chunk lands on the very same Assimp path
    // (aiScene::mTextures + a "*N" material reference), which is what the production code
    // keys off, so the data-URI form exercises it without hand-packing a binary container.
    fs::path AuthorGltfWithEmbeddedAlbedo(const fs::path& assets, const std::vector<u32>& pixels,
                                          int width, int height)
    {
        // Encode the PNG via a scratch file OUTSIDE the asset directory, then slurp its
        // bytes and delete it: the .gltf must be the only thing the importer can see, so a
        // stray .png inside Assets/ would give the loader a real file to fall back on and
        // quietly defeat the point of the fixture.
        const fs::path scratchPng = assets.parent_path() / "embed_source.png";
        if (::stbi_write_png(scratchPng.string().c_str(), width, height, 4, pixels.data(), width * 4) == 0)
        {
            return {};
        }
        std::vector<u8> pngBytes;
        {
            std::ifstream in(scratchPng, std::ios::binary);
            if (!in)
            {
                return {};
            }
            pngBytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::error_code removeEc;
        fs::remove(scratchPng, removeEc);
        if (pngBytes.empty())
        {
            return {};
        }
        const std::string pngB64 = Base64Encode(pngBytes.data(), pngBytes.size());

        // 3 positions (vec3) + 3 uvs (vec2) + 3 indices (u16) = 36 + 24 + 6 = 66 bytes.
        std::vector<u8> buffer;
        const auto pushFloat = [&buffer](float v)
        {
            u8 bytes[sizeof(float)];
            std::memcpy(bytes, &v, sizeof(float));
            buffer.insert(buffer.end(), std::begin(bytes), std::end(bytes));
        };
        const auto pushU16 = [&buffer](u16 v)
        {
            buffer.push_back(static_cast<u8>(v & 0xFFu));
            buffer.push_back(static_cast<u8>((v >> 8) & 0xFFu));
        };
        for (const auto& p : { std::array<float, 3>{ 0.f, 0.f, 0.f },
                               std::array<float, 3>{ 1.f, 0.f, 0.f },
                               std::array<float, 3>{ 0.f, 1.f, 0.f } })
        {
            pushFloat(p[0]);
            pushFloat(p[1]);
            pushFloat(p[2]);
        }
        for (const auto& uv : { std::array<float, 2>{ 0.f, 0.f },
                                std::array<float, 2>{ 1.f, 0.f },
                                std::array<float, 2>{ 0.f, 1.f } })
        {
            pushFloat(uv[0]);
            pushFloat(uv[1]);
        }
        pushU16(0);
        pushU16(1);
        pushU16(2);

        const std::string bufB64 = Base64Encode(buffer.data(), buffer.size());

        const fs::path gltfPath = assets / "embedded.gltf";
        std::ofstream gltf(gltfPath);
        gltf << R"({"asset":{"version":"2.0"},"scene":0,)"
             << R"("scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
             << R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"material":0}]}],)"
             << R"("materials":[{"name":"EmbeddedPainted","pbrMetallicRoughness":{)"
             << R"("baseColorTexture":{"index":0},"baseColorFactor":[1,1,1,1],)"
             << R"("metallicFactor":0.25,"roughnessFactor":0.75}}],)"
             << R"("textures":[{"source":0}],)"
             << R"("images":[{"mimeType":"image/png","uri":"data:image/png;base64,)" << pngB64 << R"("}],)"
             << R"("buffers":[{"byteLength":)" << buffer.size()
             << R"(,"uri":"data:application/octet-stream;base64,)" << bufB64 << R"("}],)"
             << R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36,"target":34962},)"
             << R"({"buffer":0,"byteOffset":36,"byteLength":24,"target":34962},)"
             << R"({"buffer":0,"byteOffset":60,"byteLength":6,"target":34963}],)"
             << R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
             << R"("min":[0,0,0],"max":[1,1,0]},)"
             << R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},)"
             << R"({"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]})";
        gltf.close();
        return gltfPath;
    }

    // The texture's ACTUAL contents, straight off the GPU (level 0, RGBA8). The point of
    // reading the GPU rather than a file is that it compares what the renderer will
    // sample — independent of which path (cooked file / registry handle / in-memory
    // decode) the material happened to resolve through.
    std::vector<u8> ReadTexturePixels(const Ref<Texture2D>& texture)
    {
        if (!texture || texture->GetWidth() == 0 || texture->GetHeight() == 0)
        {
            return {};
        }
        std::vector<u8> pixels(static_cast<sizet>(texture->GetWidth()) * texture->GetHeight() * 4u);
        ::glGetTextureImage(texture->GetRendererID(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                            static_cast<GLsizei>(pixels.size()), pixels.data());
        return pixels;
    }

    // Whole RGBA8 pixels against the first one: comparing bytes, a solid opaque-black block
    // (0,0,0,255) would count as varying because its alpha differs from its red.
    bool HasVaryingPixels(const std::vector<u8>& pixels)
    {
        constexpr sizet stride = 4u;
        if (pixels.size() < 2u * stride || pixels.size() % stride != 0u)
        {
            return false;
        }
        for (sizet offset = stride; offset < pixels.size(); offset += stride)
        {
            if (!std::equal(pixels.begin(), pixels.begin() + static_cast<std::ptrdiff_t>(stride),
                            pixels.begin() + static_cast<std::ptrdiff_t>(offset)))
            {
                return true;
            }
        }
        return false;
    }
} // namespace

// The .omesh dev cache: cold-import writes it, warm-load reads it. Before the cook, the
// warm load came back with a material that had NO albedo at all.
TEST_F(ImportedMaterialPackTest, EmbeddedTextureSurvivesTheOmeshCache)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const std::vector<u32> pixels = EmbeddedAlbedoPixels();
    const fs::path modelPath = AuthorGltfWithEmbeddedAlbedo(assets, pixels, 4, 4);
    ASSERT_FALSE(modelPath.empty()) << "failed to author the embedded-texture glTF fixture";

    // The fixture's whole point: there is NO texture file anywhere on disk to fall back on.
    for (const auto& entry : fs::directory_iterator(assets))
    {
        ASSERT_NE(entry.path().extension(), ".png")
            << "fixture is wrong: a loose .png exists, so the texture is not really embedded";
    }

    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");

    // ── Cold import: Assimp hands us the embedded bitmap; this is the ground truth ──
    std::vector<u8> coldPixels;
    {
        Model cold{ modelPath.string() };
        ASSERT_FALSE(cold.GetMaterials().empty()) << "the cold import produced no materials";
        Ref<Material> const material = cold.GetMaterials()[0];
        ASSERT_TRUE(material);
        Ref<Texture2D> const albedo = material->GetAlbedoMap();
        ASSERT_TRUE(albedo) << "fixture is wrong: Assimp did not surface the embedded texture at all, so this test "
                               "could never observe the serialization bug it exists to pin";
        EXPECT_TRUE(albedo->GetSpecification().SRGB) << "a baseColorTexture is a COLOUR texture";

        coldPixels = ReadTexturePixels(albedo);
        ASSERT_EQ(coldPixels.size(), pixels.size() * 4u);
        ASSERT_TRUE(HasVaryingPixels(coldPixels))
            << "the cold albedo is a uniform block — comparing it to anything would prove nothing";
    }
    // A glTF is not an OBJ, so it takes the un-prefixed cache variant (the
    // "static_uvflip_v1" prefix is the OBJ default-flipped-UV one).
    ASSERT_TRUE(MeshCache::IsMeshCacheValid(modelPath))
        << "the cold import did not write an .omesh, so the warm half below would be vacuous";

    // ── Warm load: geometry AND materials come from the .omesh, with no Assimp re-import ──
    Model warm{ modelPath.string() };
    ASSERT_FALSE(warm.GetMaterials().empty()) << "the warm load lost the materials entirely";
    Ref<Material> const warmMaterial = warm.GetMaterials()[0];
    ASSERT_TRUE(warmMaterial);

    Ref<Texture2D> const warmAlbedo = warmMaterial->GetAlbedoMap();
    ASSERT_TRUE(warmAlbedo)
        << "the warm .omesh load came back with NO albedo. An embedded texture has neither a handle nor a path, so "
           "ImportedMaterialCodec wrote an empty TextureRef and the material lost its map — the mesh renders with "
           "the factors only. Model must COOK the embedded bitmap into a real texture asset at import time.";
    EXPECT_TRUE(warmAlbedo->GetSpecification().SRGB)
        << "the albedo came back LINEAR — an embedded base-colour map must keep its sRGB intent through the cache";

    const std::vector<u8> warmPixels = ReadTexturePixels(warmAlbedo);
    ASSERT_TRUE(HasVaryingPixels(warmPixels));
    EXPECT_EQ(warmPixels, coldPixels)
        << "the albedo survived the .omesh but its CONTENT changed — the cook must round-trip the exact pixels "
           "(orientation included), not merely produce some texture";
}

// A texture that could not be read on the first import must appear once its file is good.
TEST_F(ImportedMaterialPackTest, ARepairedTextureIsNotHiddenByTheOmeshCache)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const fs::path modelPath = assets / "Repaired.obj";
    const fs::path texturePath = assets / "Repaired.tga";
    std::ofstream(assets / "Repaired.mtl") << "newmtl Rock\nKd 1 1 1\nmap_Kd Repaired.tga\n";
    std::ofstream(modelPath) << "mtllib Repaired.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\n"
                                "usemtl Rock\nf 1/1/1 2/2/1 3/3/1\n";
    std::ofstream(texturePath, std::ios::binary).flush(); // an interrupted save

    {
        Model broken{ modelPath.string() };
        ASSERT_FALSE(broken.GetMaterials().empty());
        ASSERT_FALSE(broken.GetMaterials()[0]->GetAlbedoMap()) << "the fixture's empty texture loaded";
    }

    // An uncompressed 1x1 24-bit TGA.
    constexpr std::array<u8, 21> kImage{ 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0, 40, 80, 160 };
    std::ofstream(texturePath, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(kImage.data()), kImage.size());

    Model repaired{ modelPath.string() };
    ASSERT_FALSE(repaired.GetMaterials().empty());
    EXPECT_TRUE(repaired.GetMaterials()[0]->GetAlbedoMap()) << "the cache still serves the import that missed the texture";
}

// The asset pack: what a SHIPPED build reads. The codec references textures by handle,
// so the cooked texture must be a REGISTERED asset (that is what puts it in the pack).
TEST_F(ImportedMaterialPackTest, EmbeddedTextureSurvivesTheAssetPack)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const std::vector<u32> pixels = EmbeddedAlbedoPixels();
    const fs::path modelPath = AuthorGltfWithEmbeddedAlbedo(assets, pixels, 4, 4);
    ASSERT_FALSE(modelPath.empty());

    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");

    const AssetHandle meshHandle = m_AssetManager->ImportAsset(modelPath);
    ASSERT_NE(static_cast<u64>(meshHandle), 0ULL);

    Ref<MeshSource> const cold = AssetManager::GetAsset<MeshSource>(meshHandle);
    ASSERT_TRUE(cold);
    ASSERT_FALSE(cold->GetImportedMaterials().empty()) << "the import carries no materials";
    Ref<Material> const coldMaterial = cold->GetImportedMaterials()[0];
    ASSERT_TRUE(coldMaterial);
    Ref<Texture2D> const coldAlbedo = coldMaterial->GetAlbedoMap();
    ASSERT_TRUE(coldAlbedo) << "fixture is wrong: the import surfaced no embedded albedo";

    const std::vector<u8> coldPixels = ReadTexturePixels(coldAlbedo);
    ASSERT_TRUE(HasVaryingPixels(coldPixels));

    // THE packed-runtime requirement. A packed build has no loose files and no Assimp: it
    // addresses textures purely by AssetHandle, and the pack contains exactly the assets in
    // the REGISTRY. A cooked texture that is not registered would neither be packed nor
    // addressable, so the material would ship mapless however good the .omesh looked.
    const auto descs = ImportedMaterialCodec::Describe(cold->GetImportedMaterials());
    ASSERT_FALSE(descs.empty());
    EXPECT_FALSE(descs[0].Albedo.IsEmpty())
        << "the codec wrote an EMPTY albedo TextureRef — the embedded texture has neither a handle nor a path, which "
           "is exactly how a shipped build loses it";
    EXPECT_NE(static_cast<u64>(descs[0].Albedo.Handle), 0ULL)
        << "the cooked embedded texture has no ASSET HANDLE. The path fallback is editor-only (a packed build has no "
           "loose files), so without a handle the texture is unreachable in a shipped game.";
    EXPECT_TRUE(descs[0].Albedo.SRGB);
    EXPECT_NE(static_cast<u64>(m_AssetManager->GetAssetHandleFromFilePath(descs[0].Albedo.Path)), 0ULL)
        << "the cooked texture is not in the asset registry, so the asset-pack builder (which enumerates the "
           "registry) would never include it";

    // ── Through the real pack serializer, and back ──
    Ref<MeshSource> const packed = PackRoundTrip(meshHandle);
    ASSERT_TRUE(packed);
    ASSERT_FALSE(packed->GetImportedMaterials().empty())
        << "the pack round-trip lost the imported materials — every submesh falls back to the engine default";
    Ref<Material> const packedMaterial = packed->GetImportedMaterials()[0];
    ASSERT_TRUE(packedMaterial);

    Ref<Texture2D> const packedAlbedo = packedMaterial->GetAlbedoMap();
    ASSERT_TRUE(packedAlbedo)
        << "the material came back from the asset pack with NO albedo — this is the shipped-game texture loss the "
           "cook exists to prevent";

    const std::vector<u8> packedPixels = ReadTexturePixels(packedAlbedo);
    ASSERT_TRUE(HasVaryingPixels(packedPixels));
    EXPECT_EQ(packedPixels, coldPixels) << "the packed albedo's CONTENT differs from the imported one";
    EXPECT_FLOAT_EQ(packedMaterial->GetMetallicFactor(), 0.25f); // the factors still ride along
    EXPECT_FLOAT_EQ(packedMaterial->GetRoughnessFactor(), 0.75f);
}

// The cooked texture never enters the registry FILE (#1664: the file is tracked, the cache is
// git-ignored), yet the real pack cook, which reads that file, must still ship it under the
// handle the mesh recorded, and a packed runtime must draw it.
TEST_F(ImportedMaterialPackTest, EmbeddedTextureShipsThroughThePackCookWithoutARegistryFileEntry)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const fs::path modelPath = AuthorGltfWithEmbeddedAlbedo(assets, EmbeddedAlbedoPixels(), 4, 4);
    ASSERT_FALSE(modelPath.empty());
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");

    const AssetHandle meshHandle = m_AssetManager->ImportAsset(modelPath);
    ASSERT_NE(static_cast<u64>(meshHandle), 0ULL);
    Ref<MeshSource> const cold = AssetManager::GetAsset<MeshSource>(meshHandle);
    ASSERT_TRUE(cold && !cold->GetImportedMaterials().empty());
    Ref<Texture2D> const coldAlbedo = cold->GetImportedMaterials()[0]->GetAlbedoMap();
    ASSERT_TRUE(coldAlbedo);
    const std::vector<u8> coldPixels = ReadTexturePixels(coldAlbedo);
    ASSERT_TRUE(HasVaryingPixels(coldPixels));

    const auto descs = ImportedMaterialCodec::Describe(cold->GetImportedMaterials());
    ASSERT_FALSE(descs.empty());
    const AssetHandle albedoHandle = descs[0].Albedo.Handle;
    const AssetMetadata albedoMetadata = m_AssetManager->GetMetadata(albedoHandle);
    ASSERT_TRUE(AssetRegistry::IsCacheArtefact(albedoMetadata.FilePath))
        << "fixture is wrong: the albedo is not a cooked cache artefact (" << albedoMetadata.FilePath.generic_string() << ")";
    EXPECT_EQ(static_cast<u64>(albedoHandle), static_cast<u64>(AssetRegistry::CacheArtefactHandle(albedoMetadata.FilePath)));

    ASSERT_TRUE(m_AssetManager->SerializeAssetRegistry());
    {
        std::ifstream in(Project::GetAssetRegistryPath(), std::ios::binary);
        const std::string bytes(std::istreambuf_iterator<char>(in), {});
        EXPECT_EQ(bytes.find("cache/"), std::string::npos) << "the cooked texture reached the registry file";
    }

    AssetPackBuilder::BuildSettings settings;
    settings.m_OutputPath = m_TempDir / "Package" / "AssetPack.olopack";
    settings.m_IncludeScriptModule = false;
    settings.m_IncludeLocalizationFiles = false;
    // Compression stays on, as in a real Build Game: only a compressed record embeds the pixels
    // (an uncompressed one re-reads the loose file), so it is the one that shows delivery.
    std::atomic<f32> progress{ 0.0f };
    const auto built = AssetPackBuilder::BuildFromActiveProject(settings, progress);
    ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;
    EXPECT_EQ(built.m_FailedAssetCount, 0u);

    // Move the cooked file away: Realize() resolves a texture by its path before its handle,
    // so with the file on disk the runtime would draw it without the pack having shipped it.
    std::error_code ec;
    fs::rename(assets / "cache", assets / "cache-aside", ec);
    ASSERT_FALSE(ec) << ec.message();

    struct RestoreManager
    {
        Ref<AssetManagerBase> Previous = Project::GetAssetManager();
        ~RestoreManager()
        {
            Project::SetAssetManager(Previous);
        }
    } restore;
    auto runtime = Ref<RuntimeAssetManager>::Create(false);
    ASSERT_TRUE(runtime->LoadAssetPack(settings.m_OutputPath));
    Project::SetAssetManager(runtime);
    const auto packed = runtime->GetAsset(meshHandle).As<MeshSource>();
    ASSERT_TRUE(packed && !packed->GetImportedMaterials().empty());
    Ref<Texture2D> const packedAlbedo = packed->GetImportedMaterials()[0]->GetAlbedoMap();
    ASSERT_TRUE(packedAlbedo) << "the packed runtime lost the embedded texture: the pack cook did not ship the "
                                 "cache artefact";
    EXPECT_EQ(static_cast<u64>(packedAlbedo->GetHandle()), static_cast<u64>(albedoHandle));
    EXPECT_EQ(packedAlbedo->GetWidth(), coldAlbedo->GetWidth());
    EXPECT_EQ(packedAlbedo->GetHeight(), coldAlbedo->GetHeight());
    // BC7 is lossy, and this fixture's 16 unrelated colours in one 4x4 block are its worst case,
    // so the content is checked for being the texture at all, not for exact pixels.
    EXPECT_TRUE(HasVaryingPixels(ReadTexturePixels(packedAlbedo))) << "the packed albedo is blank";
}

// A fresh checkout has no Assets/cache/: the pack build's own mesh load cooks the texture.
// Model registers that file with the project's manager, not the build's temporary one, so
// without a second pass the pack shipped the mesh but not the texture it records (#1664).
TEST_F(ImportedMaterialPackTest, ATextureCookedDuringThePackBuildShipsInThePack)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const fs::path modelPath = AuthorGltfWithEmbeddedAlbedo(assets, EmbeddedAlbedoPixels(), 4, 4);
    ASSERT_FALSE(modelPath.empty());
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");

    const AssetHandle meshHandle = m_AssetManager->ImportAsset(modelPath);
    ASSERT_NE(static_cast<u64>(meshHandle), 0ULL);
    // Importing the model already cooked its texture; take the build back to a fresh checkout,
    // where neither the cooked file nor the mesh cache that records it exists.
    std::error_code ec;
    fs::remove_all(assets / "cache", ec);
    ASSERT_FALSE(ec) << ec.message();
    MeshCache::InvalidateCache(modelPath);
    MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
    ASSERT_TRUE(m_AssetManager->SerializeAssetRegistry());

    AssetPackBuilder::BuildSettings settings;
    settings.m_OutputPath = m_TempDir / "Package" / "AssetPack.olopack";
    settings.m_IncludeScriptModule = false;
    settings.m_IncludeLocalizationFiles = false;
    std::atomic<f32> progress{ 0.0f };
    const auto built = AssetPackBuilder::BuildFromActiveProject(settings, progress);
    ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;
    EXPECT_EQ(built.m_FailedAssetCount, 0u);

    std::vector<fs::path> cookedFiles;
    for (const auto& entry : fs::recursive_directory_iterator(assets / "cache"))
    {
        if (entry.is_regular_file() && entry.path().extension() == ".png")
            cookedFiles.push_back(entry.path());
    }
    ASSERT_EQ(cookedFiles.size(), 1u) << "the build's mesh load did not cook exactly the one embedded texture";
    const fs::path cookedKey = EditorAssetManager::MakeRegistryKey(cookedFiles[0], Project::GetProjectDirectory());
    const AssetHandle cookedHandle = AssetRegistry::CacheArtefactHandle(cookedKey);

    // With the file on disk the runtime would draw it by path whether or not the pack shipped it.
    fs::rename(assets / "cache", assets / "cache-aside", ec);
    ASSERT_FALSE(ec) << ec.message();

    struct RestoreManager
    {
        Ref<AssetManagerBase> Previous = Project::GetAssetManager();
        ~RestoreManager()
        {
            Project::SetAssetManager(Previous);
        }
    } restore;
    auto runtime = Ref<RuntimeAssetManager>::Create(false);
    ASSERT_TRUE(runtime->LoadAssetPack(settings.m_OutputPath));
    Project::SetAssetManager(runtime);
    const auto packed = runtime->GetAsset(meshHandle).As<MeshSource>();
    ASSERT_TRUE(packed && !packed->GetImportedMaterials().empty());
    Ref<Texture2D> const packedAlbedo = packed->GetImportedMaterials()[0]->GetAlbedoMap();
    ASSERT_TRUE(packedAlbedo) << "the texture the build cooked is not in the pack, though the packed mesh records it";
    EXPECT_EQ(static_cast<u64>(packedAlbedo->GetHandle()), static_cast<u64>(cookedHandle));
    EXPECT_TRUE(HasVaryingPixels(ReadTexturePixels(packedAlbedo))) << "the packed albedo is blank";
}

// STABILITY: the cooked texture's handle must not change between imports. If it did, the
// asset pack would churn on every build and any scene reference to the texture would rot.
// The cooked filename is derived from FNV-1a-64(model path | Assimp texture ref) + the
// colour-space intent — no counters, no timestamps — and ImportAsset returns the EXISTING
// handle for a path it has already registered.
TEST_F(ImportedMaterialPackTest, CookedEmbeddedTextureKeepsAStableHandleAcrossReimports)
{
    OLO_ENSURE_GPU_OR_SKIP();

    const fs::path assets = m_TempDir / "Assets";
    const fs::path modelPath = AuthorGltfWithEmbeddedAlbedo(assets, EmbeddedAlbedoPixels(), 4, 4);
    ASSERT_FALSE(modelPath.empty());

    const auto importAndDescribeAlbedo = [&]() -> ImportedMaterialCodec::TextureRef
    {
        MeshCache::InvalidateCache(modelPath);
        MeshCache::InvalidateCache(modelPath, "static_uvflip_v1");
        Model model{ modelPath.string() };
        EXPECT_FALSE(model.GetMaterials().empty());
        const auto descs = ImportedMaterialCodec::Describe(model.GetMaterials());
        return descs.empty() ? ImportedMaterialCodec::TextureRef{} : descs[0].Albedo;
    };

    const ImportedMaterialCodec::TextureRef first = importAndDescribeAlbedo();
    ASSERT_NE(static_cast<u64>(first.Handle), 0ULL) << "the first import did not cook a handled texture";

    const ImportedMaterialCodec::TextureRef second = importAndDescribeAlbedo();
    EXPECT_EQ(static_cast<u64>(second.Handle), static_cast<u64>(first.Handle))
        << "re-importing the same model produced a DIFFERENT handle for the same embedded texture. The asset pack "
           "would change on every build and every scene reference to the texture would rot.";
    EXPECT_EQ(second.Path, first.Path)
        << "the cooked filename is not deterministic";

    // Exactly ONE cooked file for the one embedded texture — a counter-based or random
    // name would have left a second copy behind.
    const fs::path cookedDir = assets / "cache" / "embedded";
    ASSERT_TRUE(fs::exists(cookedDir));
    sizet cooked = 0;
    for (const auto& entry : fs::directory_iterator(cookedDir))
    {
        cooked += (entry.path().extension() == ".png") ? 1u : 0u;
    }
    EXPECT_EQ(cooked, 1u) << "re-import duplicated the cooked texture instead of reusing it";
}
