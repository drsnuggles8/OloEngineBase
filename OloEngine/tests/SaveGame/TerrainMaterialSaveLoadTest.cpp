// OLO_TEST_LAYER: unit
// =============================================================================
// TerrainMaterialSaveLoadTest -- found by the CP1 package check, #2163.
//
// A save game does not carry a terrain's material layers. A restore takes them from
// the matching terrain of the scene it loads over, as it does a sprite's texture.
// Without that the terrain drew the built-in grass after every load.
// =============================================================================

#include "OloEnginePCH.h"

#include "StubTexture2D.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainChunkManager.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "UndoRedo/SpecializedCommands.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <optional>
#include <utility>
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

        // The same ground with its weights written by layer rules, as the
        // editor holds it after its first ticks: painted over and not saved.
        TerrainComponent& AddPaintedAutoGround(Scene& scene)
        {
            auto& terrain = AddGround(scene, kGround, "Snow", { 0.88f, 0.91f, 0.96f }).GetComponent<TerrainComponent>();
            terrain.m_AutoMaterial = true;
            terrain.m_LayerRules.Add(TerrainLayerRule{});
            terrain.m_AutoSplatNeedsRebuild = false;
            terrain.m_Material->SetHandPainted(true);
            return terrain;
        }

        // Changes the ground in two places, as a grade in Play does. Returns the
        // region that holds both.
        std::optional<glm::uvec4> Grade(TerrainComponent& terrain)
        {
            TArray<f32> heights;
            heights.Init(0.5f, 16 * 16);
            terrain.m_TerrainData = TerrainData::FromCPUHeights(16, std::move(heights));
            const std::array<f32, 4> dug{ 0.1f, 0.1f, 0.1f, 0.1f };
            const std::array<f32, 1> peak{ 1.0f };
            EXPECT_FALSE(terrain.m_TerrainData->GetReplacedRegion());
            EXPECT_TRUE(terrain.m_TerrainData->ReplaceRegion(2, 3, 2, 2, dug));
            EXPECT_TRUE(terrain.m_TerrainData->ReplaceRegion(8, 9, 1, 1, peak));
            return glm::uvec4(2, 3, 9, 10);
        }

        constexpr u32 kSplatRes = 4;
        constexpr u32 kSplatBytes = kSplatRes * kSplatRes * 4;

        TArray<u8> Weights(const u8 value)
        {
            TArray<u8> weights;
            weights.Init(value, static_cast<i32>(kSplatBytes));
            return weights;
        }

        // A splatmap that a GPU brush filled with `painted`. It keeps what is
        // uploaded to it. Its readback returns `Bytes` bytes, or fails without any.
        class PaintedSplatmap final : public StubTexture2D
        {
          public:
            PaintedSplatmap(const u8 painted, const u32 bytes)
                : StubTexture2D(0), Pixels(Weights(painted)), Bytes(bytes)
            {
            }
            bool GetData(TArray64<u8>& outData, u32) const override
            {
                if (Bytes == 0)
                    return false;
                outData.Reset();
                outData.Append(Pixels.GetData(), static_cast<i64>(Bytes));
                return true;
            }
            void SubImage(u32 x, u32 y, u32 width, u32 height, const void* data, u32) override
            {
                for (u32 row = 0; row < height; ++row)
                    std::memcpy(&Pixels[static_cast<i32>(((y + row) * kSplatRes + x) * 4)],
                                static_cast<const u8*>(data) + row * width * 4, width * 4);
            }

            TArray<u8> Pixels;
            u32 Bytes;
        };

        // Weights of 10 in the mirror, and a stroke of 20 and 30 on the GPU. The
        // readback of the second plane returns `secondBytes` bytes.
        Ref<PaintedSplatmap> AddStroke(TerrainMaterial& material, const u32 secondBytes)
        {
            auto second = Ref<PaintedSplatmap>::Create(u8{ 30 }, secondBytes);
            material.SetSplatmapsForTesting({ Ref<PaintedSplatmap>::Create(u8{ 20 }, kSplatBytes), second },
                                            { Weights(10), Weights(10) }, kSplatRes);
            material.MarkSplatmapsGPUModified();
            return second;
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

    // A load whose checkpoint lets the rules write the weights generated them into
    // the material the scene shares, over paint the editor had not saved (#2193).
    TEST(TerrainMaterialSaveLoad, ALoadThatGeneratesWeightsLeavesTheScenesPaintAlone)
    {
        std::vector<u8> save;
        {
            auto played = Scene::Create();
            AddPaintedAutoGround(*played).m_ProceduralSeed = 7;
            save = SaveGameSerializer::CaptureSceneState(*played);
        }
        auto scene = Scene::Create();
        auto& edited = AddPaintedAutoGround(*scene);
        edited.m_AutoMaterial = false; // painted by hand only, unlike the checkpoint
        const Ref<TerrainMaterial> editorsMaterial = edited.m_Material;
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));

        const auto& terrain = scene->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
        ASSERT_TRUE(terrain.m_AutoMaterial);
        ASSERT_TRUE(terrain.m_Material);
        EXPECT_NE(terrain.m_Material.Raw(), editorsMaterial.Raw()) << "the rules write over the editor's paint";
        EXPECT_TRUE(editorsMaterial->IsHandPainted());
        EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild) << "other ground needs other weights";
        ASSERT_EQ(terrain.m_Material->GetLayerCount(), 1u);
        EXPECT_EQ(terrain.m_Material->GetLayer(0).Name.ToStdString(), "Snow");
        EXPECT_EQ(terrain.m_Material->GetLayerArrays().Raw(), editorsMaterial->GetLayerArrays().Raw());
    }

    TEST(TerrainMaterialSaveLoad, ALoadOverTheSameGroundKeepsItsPaint)
    {
        auto scene = Scene::Create();
        const Ref<TerrainMaterial> editorsMaterial = AddPaintedAutoGround(*scene).m_Material;
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));

        const auto& terrain = scene->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
        ASSERT_TRUE(terrain.m_Material);
        EXPECT_NE(terrain.m_Material.Raw(), editorsMaterial.Raw());
        EXPECT_TRUE(terrain.m_Material->IsHandPainted());
        EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild) << "the first tick paints the rules over the author's weights";
        EXPECT_TRUE(terrain.m_NeedsRebuild) << "the ground itself is built again";
    }

    // The rules write the weights of a graded part again. The checkpoint brings the
    // ungraded ground back, and those weights do not fit it (#2193).
    TEST(TerrainMaterialSaveLoad, ALoadOverGradedGroundKeepsThePaintAndMarksTheGradedPart)
    {
        auto scene = Scene::Create();
        auto& played = AddPaintedAutoGround(*scene);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        const auto graded = Grade(played);

        // The second load comes before the ground of the first is built.
        for (int load = 0; load < 2; ++load)
        {
            SCOPED_TRACE(load);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));
            const auto& terrain = scene->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
            EXPECT_FALSE(terrain.m_TerrainData) << "the ground is not built from its source again";
            EXPECT_TRUE(terrain.m_Material->IsHandPainted());
            EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild);
            EXPECT_TRUE(terrain.m_AutoSplatRefreshRegion == graded) << "the graded part keeps the weights of the later grade";
        }
    }

    // Play copies the scene before any quick load: its rules must not reach the
    // edit scene's weights either.
    TEST(TerrainMaterialSaveLoad, ThePlayCopyOfAPaintedAutoTerrainHasItsOwnWeights)
    {
        auto scene = Scene::Create();
        auto& edited = AddPaintedAutoGround(*scene);
        const auto playedTerrain = [](const Ref<Scene>& copy) -> const TerrainComponent&
        { return copy->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>(); };

        auto play = Scene::Copy(scene);
        EXPECT_NE(playedTerrain(play).m_Material.Raw(), edited.m_Material.Raw());
        EXPECT_FALSE(playedTerrain(play).m_AutoSplatNeedsRebuild) << "Play drops the unsaved paint";
        EXPECT_FALSE(playedTerrain(play).m_AutoSplatRefreshRegion);

        // Play builds the ground from its source, without the grade.
        const auto graded = Grade(edited);
        play = Scene::Copy(scene);
        EXPECT_FALSE(playedTerrain(play).m_AutoSplatNeedsRebuild);
        EXPECT_TRUE(playedTerrain(play).m_AutoSplatRefreshRegion == graded) << "Play keeps the graded ground's weights";

        // Nothing painted: the rules write the copy's weights, into its own maps.
        edited.m_Material->SetHandPainted(false);
        play = Scene::Copy(scene);
        EXPECT_NE(playedTerrain(play).m_Material.Raw(), edited.m_Material.Raw());
        EXPECT_TRUE(playedTerrain(play).m_AutoSplatNeedsRebuild);
    }

    // The inspector's undo assigns the whole component back.
    TEST(TerrainMaterialSaveLoad, AnUndoneTerrainEditKeepsThePaintUnlessTheRulesReadIt)
    {
        auto scene = Scene::Create();
        auto& terrain = AddPaintedAutoGround(*scene);
        const TerrainComponent snapshot = terrain;

        terrain.m_MorphRegion = 0.5f;
        terrain = snapshot;
        EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild) << "undoing an unrelated field paints the rules over the strokes";

        EXPECT_FALSE(terrain.m_AutoSplatRefreshRegion);

        // An undo builds the ground from its source, so a grade is gone too.
        const auto graded = Grade(terrain);
        terrain.m_MorphRegion = 0.5f;
        terrain = snapshot;
        EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild);
        EXPECT_TRUE(terrain.m_AutoSplatRefreshRegion == graded);

        terrain.m_HeightScale *= 2.0f;
        terrain = snapshot;
        EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild);
        EXPECT_FALSE(terrain.m_AutoSplatRefreshRegion);
    }

    // The GPU brush, its undo and erosion change the heights without a grade. Play
    // and an inspector undo build the ground from before them (#2193).
    TEST(TerrainMaterialSaveLoad, PaintOnSculptedOrErodedGroundIsWrittenAgainThere)
    {
        const std::pair<std::optional<glm::uvec4>, glm::uvec4> edits[] = {
            { glm::uvec4(2, 3, 5, 7), { 2, 3, 5, 7 } },     // a stroke
            { glm::uvec4(12, 0, 20, 4), { 12, 0, 16, 4 } }, // its rectangle passes the edge
            { std::nullopt, { 0, 0, 16, 16 } },             // erosion
        };
        for (const auto& [edit, expected] : edits)
        {
            SCOPED_TRACE(expected.x);
            auto scene = Scene::Create();
            auto& terrain = AddPaintedAutoGround(*scene);
            const TerrainComponent snapshot = terrain;
            TArray<f32> heights;
            heights.Init(0.5f, 16 * 16);
            terrain.m_TerrainData = TerrainData::FromCPUHeights(16, std::move(heights));
            terrain.m_TerrainData->MarkGPUModified(edit);

            const auto play = Scene::Copy(scene);
            const auto& played = play->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
            EXPECT_FALSE(played.m_AutoSplatNeedsRebuild);
            EXPECT_TRUE(played.m_AutoSplatRefreshRegion == expected) << "Play keeps the weights of ground it does not have";

            terrain = snapshot;
            EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild);
            EXPECT_TRUE(terrain.m_AutoSplatRefreshRegion == expected) << "the undo keeps the weights of ground it drops";
        }
    }

    // The simulation levels a restored site again before the first frame builds the
    // ground. That must not cost the paint beside it (#2193).
    TEST(TerrainMaterialSaveLoad, AGradeBeforeTheFirstBuildKeepsThePaintBesideIt)
    {
        auto scene = Scene::Create();
        const auto graded = Grade(AddPaintedAutoGround(*scene));
        ASSERT_TRUE(graded);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));

        const Entity ground = *scene->TryGetEntityWithUUID(UUID(kGround));
        auto& terrain = scene->TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
        TArray<f32> heights;
        heights.Init(0.5f, 16 * 16);
        terrain.m_TerrainData = TerrainData::FromCPUHeights(16, std::move(heights));
        const std::array<f32, 2> levelled{ 0.2f, 0.2f };
        ASSERT_TRUE(scene->EditTerrainHeights(ground, 11, 4, 2, 1, levelled));
        EXPECT_TRUE(terrain.m_NeedsRebuild);
        EXPECT_FALSE(terrain.m_AutoSplatNeedsRebuild) << "the first build drops all the paint the load kept";
        EXPECT_TRUE(terrain.m_AutoSplatRefreshRegion == glm::uvec4(2, 3, 13, 10));

        // Weights that the rules still have to write stay due.
        terrain.m_AutoSplatNeedsRebuild = true;
        ASSERT_TRUE(scene->EditTerrainHeights(ground, 11, 4, 2, 1, levelled));
        EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild);

        // A ground that is built again gets all its weights again.
        terrain.m_AutoSplatNeedsRebuild = false;
        terrain.m_ChunkManager = Ref<TerrainChunkManager>::Create();
        ASSERT_TRUE(scene->EditTerrainHeights(ground, 11, 4, 2, 1, levelled));
        EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild);
    }

    // One plane without the other is a state the terrain never had (#2193).
    TEST(TerrainMaterialSaveLoad, AFailedReadbackLeavesTheWeightsStale)
    {
        for (const u32 secondBytes : { 0u, kSplatBytes / 2 })
        {
            SCOPED_TRACE(secondBytes);
            auto material = Ref<TerrainMaterial>::Create();
            auto second = AddStroke(*material, secondBytes);

            EXPECT_FALSE(material->SyncSplatmapsFromGPU());
            EXPECT_TRUE(material->AreCPUSplatmapsStale());
            EXPECT_TRUE(std::as_const(*material).GetSplatmapData(0) == Weights(10)) << "half of the stroke arrived";
            EXPECT_TRUE(std::as_const(*material).GetSplatmapData(1) == Weights(10));
            EXPECT_FALSE(material->CopyWithOwnSplatmaps(true)) << "the weights from before the stroke are copied as paint";

            // An upload of one part does not bring the rest of the stroke back. It
            // replaces the stroke only where it writes.
            material->UploadSplatmapRegion(0, 1, 2, 1, 1);
            EXPECT_TRUE(material->AreCPUSplatmapsStale());

            second->Bytes = kSplatBytes;
            EXPECT_TRUE(material->SyncSplatmapsFromGPU());
            EXPECT_FALSE(material->AreCPUSplatmapsStale());
            TArray<u8> uploaded = Weights(20);
            for (i32 channel = 0; channel < 4; ++channel)
                uploaded[static_cast<i32>((2 * kSplatRes + 1) * 4) + channel] = 10;
            EXPECT_TRUE(std::as_const(*material).GetSplatmapData(0) == uploaded);
            EXPECT_TRUE(std::as_const(*material).GetSplatmapData(1) == Weights(30));
        }
    }

    TEST(TerrainMaterialSaveLoad, PlayAndALoadLetTheRulesWriteWeightsWhenThePaintCannotBeRead)
    {
        auto scene = Scene::Create();
        Ref<TerrainMaterial> editorsMaterial = AddPaintedAutoGround(*scene).m_Material;
        (void)AddStroke(*editorsMaterial, 0);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        const auto expectRulesWrite = [&editorsMaterial](Scene& world)
        {
            const auto& terrain = world.TryGetEntityWithUUID(UUID(kGround))->GetComponent<TerrainComponent>();
            ASSERT_TRUE(terrain.m_Material);
            EXPECT_NE(terrain.m_Material.Raw(), editorsMaterial.Raw());
            EXPECT_EQ(terrain.m_Material->GetLayerCount(), 1u);
            EXPECT_FALSE(terrain.m_Material->IsHandPainted());
            EXPECT_FALSE(terrain.m_Material->HasCPUSplatmaps());
            EXPECT_TRUE(terrain.m_AutoSplatNeedsRebuild) << "nothing writes the new terrain's weights";
            EXPECT_TRUE(editorsMaterial->IsHandPainted());
            EXPECT_TRUE(editorsMaterial->AreCPUSplatmapsStale()) << "the stroke cannot be read later";
        };

        auto play = Scene::Copy(scene);
        {
            SCOPED_TRACE("Play");
            expectRulesWrite(*play);
        }
        SCOPED_TRACE("load");
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));
        expectRulesWrite(*scene);
    }

    // The rules wrote the weights after the stroke. Undo and redo write the paint
    // back, and Play or a load must then keep it (#2193).
    TEST(TerrainMaterialSaveLoad, UndoAndRedoOfABrushStrokeCountAsPaint)
    {
        auto material = Ref<TerrainMaterial>::Create();
        (void)AddStroke(*material, kSplatBytes);
        TArray<u8> before;
        before.Init(u8{ 1 }, 4);
        TArray<u8> after;
        after.Init(u8{ 2 }, 4);
        TerrainPaintCommand stroke(material, 1, 1, 0, 1, 1, before, after);

        const auto expectPaint = [&material](const u8 value)
        {
            EXPECT_EQ(std::as_const(*material).GetSplatmapData(1)[4], value);
            EXPECT_TRUE(material->IsHandPainted());
        };
        material->SetHandPainted(false);
        stroke.Execute();
        expectPaint(2);
        material->SetHandPainted(false);
        stroke.Undo();
        expectPaint(1);
    }
} // namespace OloEngine::Tests
