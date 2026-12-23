// OLO_TEST_LAYER: unit
// =============================================================================
// TerrainMaterialSaveLoadTest -- found by the CP1 package check, #2163.
//
// A save game does not carry a terrain's material layers. A restore takes them from
// the matching terrain of the scene it loads over, as it does a sprite's texture.
// Without that the terrain drew the built-in grass after every load.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <gtest/gtest.h>

#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u64 kGround = 0x2163;

        Entity AddGround(Scene& scene, const u64 id, const char* layerName, const glm::vec3& color)
        {
            Entity ground = scene.CreateEntityWithUUID(UUID(id), "Ground");
            auto& terrain = ground.AddComponent<TerrainComponent>();
            terrain.m_Material = Ref<TerrainMaterial>::Create();
            TerrainLayer layer;
            layer.Name = layerName;
            layer.BaseColor = color;
            terrain.m_Material->AddLayer(layer);
            return ground;
        }
    } // namespace

    TEST(TerrainMaterialSaveLoad, ARestoredTerrainKeepsTheScenesLayers)
    {
        std::vector<u8> save;
        {
            auto played = Scene::Create();
            AddGround(*played, kGround, "Snow", { 0.88f, 0.91f, 0.96f }).GetComponent<TerrainComponent>().m_HeightScale = 321.0f;
            save = SaveGameSerializer::CaptureSceneState(*played);
        }
        ASSERT_FALSE(save.empty());

        auto loaded = Scene::Create();
        AddGround(*loaded, kGround, "Snow", { 0.88f, 0.91f, 0.96f });
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));

        const auto ground = loaded->TryGetEntityWithUUID(UUID(kGround));
        ASSERT_TRUE(ground && ground->HasComponent<TerrainComponent>());
        const auto& terrain = ground->GetComponent<TerrainComponent>();
        EXPECT_FLOAT_EQ(terrain.m_HeightScale, 321.0f) << "the save's own values did not come back";
        ASSERT_TRUE(terrain.m_Material) << "the restored terrain draws the built-in grass";
        ASSERT_EQ(terrain.m_Material->GetLayerCount(), 1u);
        EXPECT_EQ(terrain.m_Material->GetLayer(0).Name.ToStdString(), "Snow");
        EXPECT_FLOAT_EQ(terrain.m_Material->GetLayer(0).BaseColor.b, 0.96f);
        EXPECT_TRUE(terrain.m_MaterialNeedsRebuild) << "the new terrain never binds the layers to its splatmap";
        EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild);
    }

    // The layers belong to one terrain, not to whichever the scene has.
    TEST(TerrainMaterialSaveLoad, ATerrainTheSceneDoesNotHaveTakesNoOtherTerrainsLayers)
    {
        std::vector<u8> save;
        {
            auto played = Scene::Create();
            AddGround(*played, kGround + 1, "Sand", { 0.8f, 0.7f, 0.5f });
            save = SaveGameSerializer::CaptureSceneState(*played);
        }
        auto loaded = Scene::Create();
        AddGround(*loaded, kGround, "Snow", { 0.88f, 0.91f, 0.96f });
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        const auto ground = loaded->TryGetEntityWithUUID(UUID(kGround + 1));
        ASSERT_TRUE(ground && ground->HasComponent<TerrainComponent>());
        EXPECT_FALSE(ground->GetComponent<TerrainComponent>().m_Material);
    }
} // namespace OloEngine::Tests
