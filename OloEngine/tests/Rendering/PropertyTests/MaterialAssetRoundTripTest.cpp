#include "OloEnginePCH.h"

// OLO_TEST_LAYER: integration

// =============================================================================
// MaterialAssetRoundTripTest (issue #2162)
//
// A MaterialAsset through MaterialAssetSerializer and back. The record holds the
// typed PBR factors and the by-name uniforms in one block. The factors used to
// come back as uniforms, so a loaded material had default factors, and saving it
// again wrote each of them twice; and only float and vec3 uniforms were written.
//
// The second save is compared byte for byte: the uniforms are written in the
// container's order, and an asset that is loaded and saved unchanged must not
// change on disk.
//
// Runs with Renderer3D up: loading a material takes its shader from the
// renderer's library, and would register one there if it were missing.
// =============================================================================

#include "ProjectIsolation.h"
#include "RendererAttachedTest.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MaterialAsset.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Serialization/AssetPackFile.h"
#include "OloEngine/Serialization/FileStream.h"

#include <glm/glm.hpp>
#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>

using namespace OloEngine;        // NOLINT(google-build-using-namespace)
using namespace OloEngine::Tests; // NOLINT(google-build-using-namespace)

namespace
{
    namespace fs = std::filesystem;

    class MaterialAssetRoundTripTest : public RendererAttachedTest
    {
      protected:
        void BuildScene() override {}

        void TearDown() override
        {
            m_ProjectGuard.reset();
            RendererAttachedTest::TearDown();
        }

        void OpenProject()
        {
            m_TempDir = OloEngine::Tests::TempDir();
            m_ProjectGuard.emplace();
            ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(m_TempDir, "MaterialAssetRoundTripTest"));
        }

        // The text the serializer writes for `asset`, and the asset read from it.
        Ref<MaterialAsset> SaveAndLoad(const Ref<MaterialAsset>& asset, std::string& outText)
        {
            const AssetHandle handle = AssetManager::AddMemoryOnlyAsset(asset);
            const fs::path path = m_TempDir / "material.pack";
            const MaterialAssetSerializer serializer;
            AssetSerializationInfo info{};
            {
                FileStreamWriter writer(path);
                EXPECT_TRUE(serializer.SerializeToAssetPack(handle, writer, info));
            }
            {
                FileStreamReader reader(path);
                reader.ReadString(outText);
            }
            AssetPackFile::AssetInfo record{};
            record.Handle = handle;
            record.PackedOffset = info.Offset;
            record.PackedSize = info.Size;
            record.Type = AssetType::Material;
            FileStreamReader reader(path);
            return serializer.DeserializeFromAssetPack(reader, record).As<MaterialAsset>();
        }

        fs::path m_TempDir;
        std::optional<ProjectIsolation::ScopedProjectRestore> m_ProjectGuard;
    };
} // namespace

TEST_F(MaterialAssetRoundTripTest, FactorsAndUniformsComeBackAndASecondSaveIsIdentical)
{
    OLO_ENSURE_GPU_OR_SKIP();
    ASSERT_NO_FATAL_FAILURE(OpenProject());

    const Ref<Shader> shader = Renderer3D::GetShaderLibrary().Get("PBR_MultiLight");
    ASSERT_TRUE(shader);
    Ref<Material> material = Material::Create(shader);
    material->SetBaseColorFactor({ 0.25f, 0.5f, 0.75f, 0.5f });
    material->SetEmissiveFactor({ 1.0f, 2.0f, 3.0f, 0.0f });
    material->SetMetallicFactor(0.875f);
    material->SetRoughnessFactor(0.125f);
    for (u32 i = 0; i < 24; ++i)
        material->Set("u_Param" + std::to_string((i * 7u) % 24u), static_cast<f32>(i));
    material->Set("u_Tint", glm::vec3(0.1f, 0.2f, 0.3f));
    material->Set("u_UseDetail", true);
    material->Set("u_Mode", -3);
    material->Set("u_Mask", 0xFFFF'FFFFu);
    material->Set("u_Offset", glm::vec2(0.5f, 1.5f));
    material->Set("u_Plane", glm::vec4(1.0f, 2.0f, 3.0f, 4.0f));
    material->Set("u_Cell", glm::ivec3(1, -2, 3));
    glm::mat4 transform(1.0f);
    transform[3] = { 5.0f, 6.0f, 7.0f, 1.0f };
    material->Set("u_Transform", transform);

    std::string firstText;
    const Ref<MaterialAsset> loadedAsset = SaveAndLoad(Ref<MaterialAsset>::Create(material), firstText);
    ASSERT_TRUE(loadedAsset);
    const Ref<Material> loaded = loadedAsset->GetMaterial();

    EXPECT_FLOAT_EQ(loaded->GetBaseColorFactor().y, 0.5f);
    EXPECT_FLOAT_EQ(loaded->GetBaseColorFactor().w, 0.5f);
    EXPECT_FLOAT_EQ(loaded->GetEmissiveFactor().z, 3.0f);
    EXPECT_FLOAT_EQ(loaded->GetMetallicFactor(), 0.875f);
    EXPECT_FLOAT_EQ(loaded->GetRoughnessFactor(), 0.125f);
    for (u32 i = 0; i < 24; ++i)
        EXPECT_FLOAT_EQ(loaded->GetFloat("u_Param" + std::to_string((i * 7u) % 24u)), static_cast<f32>(i));
    EXPECT_FLOAT_EQ(loaded->GetVector3("u_Tint").z, 0.3f);
    EXPECT_TRUE(loaded->GetBool("u_UseDetail"));
    EXPECT_EQ(loaded->GetInt("u_Mode"), -3);
    EXPECT_EQ(loaded->GetUInt("u_Mask"), 0xFFFF'FFFFu);
    EXPECT_FLOAT_EQ(loaded->GetVector2("u_Offset").y, 1.5f);
    EXPECT_FLOAT_EQ(loaded->GetVector4("u_Plane").w, 4.0f);
    EXPECT_EQ(loaded->GetIntVector3("u_Cell").y, -2);
    EXPECT_FLOAT_EQ(loaded->GetMatrix4("u_Transform")[3].z, 7.0f);

    std::string secondText;
    ASSERT_TRUE(SaveAndLoad(loadedAsset, secondText));
    EXPECT_EQ(firstText, secondText) << "loading a material and saving it unchanged rewrote the asset";
}

// The by-name uniforms skip the factors' checks. A NaN or an infinity in the
// file is dropped on load, and the shader keeps its own default.
TEST_F(MaterialAssetRoundTripTest, ANonFiniteUniformIsDroppedOnLoad)
{
    OLO_ENSURE_GPU_OR_SKIP();
    ASSERT_NO_FATAL_FAILURE(OpenProject());

    const Ref<Shader> shader = Renderer3D::GetShaderLibrary().Get("PBR_MultiLight");
    ASSERT_TRUE(shader);
    Ref<Material> material = Material::Create(shader);
    material->Set("u_Finite", 2.5f);
    material->Set("u_NotANumber", std::numeric_limits<f32>::quiet_NaN());
    material->Set("u_Infinite", glm::vec3(1.0f, std::numeric_limits<f32>::infinity(), 1.0f));

    std::string text;
    const Ref<MaterialAsset> loadedAsset = SaveAndLoad(Ref<MaterialAsset>::Create(material), text);
    ASSERT_TRUE(loadedAsset);
    const Ref<Material> loaded = loadedAsset->GetMaterial();

    EXPECT_FLOAT_EQ(loaded->GetFloat("u_Finite"), 2.5f);
    EXPECT_TRUE(std::isfinite(loaded->GetFloat("u_NotANumber"))) << "a NaN float uniform survived the load";
    EXPECT_TRUE(std::isfinite(loaded->GetVector3("u_Infinite").y)) << "an infinite vec3 uniform survived the load";
}
