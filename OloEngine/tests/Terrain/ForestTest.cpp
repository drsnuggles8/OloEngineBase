// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "../TestTempDir.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>
#include <array>
#include <cstddef>
#include <fstream>
#include <limits>
#include <new>
#include <sstream>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 128;
        constexpr f32 kExtent = 128.0f;

        Ref<TerrainData> Field(f32 height)
        {
            TArray<f32> heights;
            heights.Init(height, 65 * 65);
            return TerrainData::FromCPUHeights(65, std::move(heights));
        }

        FoliageLayer Species()
        {
            FoliageLayer layer;
            layer.Density = 0.1f;
            layer.MinHeight = 12.0f;
            layer.MaxHeight = 18.0f;
            layer.UseAltitudeBand = true;
            layer.MaxAltitude = 1200.0f;
            layer.MaxSlopeAngle = 40.0f;
            return layer;
        }

        TArray<FoliagePlacement::Placement> Place(const TerrainData& field, const FoliageLayer& layer, const ForestMask& mask)
        {
            auto snapshot = FoliagePlacement::SnapshotMasks(nullptr, &field);
            snapshot.Forest = mask;
            TArray<FoliagePlacement::Placement> plants;
            FoliagePlacement::GenerateLayer(layer, 0, field.GetHeightData(), field.GetResolution(),
                                            snapshot, kExtent, kExtent, 1500.0f, plants);
            return plants;
        }

        u8 Cover(const ForestImage& image, u32 x, u32 z)
        {
            return image.Pixels[(z * image.Size + x) * 4 + 3];
        }
    } // namespace

    TEST(Forest, MaskSlopeAndAltitudeFilterActualRootsAndDistantHabitat)
    {
        ForestMask mask;
        mask.Openings.Add(glm::vec3(64, 64, 20));
        TArray<FoliageLayer> layers;
        layers.Add(Species());
        const auto check = [&](const TerrainData& field, bool viable)
        {
            const auto trees = Place(field, layers[0], mask);
            const auto horizon = ForestImage::FromHabitat(kSize, field, {}, { kExtent, kExtent, 1500 }, layers, mask, {});
            ASSERT_EQ(horizon.Size, kSize);
            EXPECT_EQ(Cover(horizon, 64, 64), 0);
            EXPECT_EQ(Cover(horizon, 30, 30) > 0, viable);
            EXPECT_EQ(trees.Num() > 0, viable);
            for (const auto& tree : trees)
                EXPECT_GE(glm::distance(glm::vec2(tree.m_Row.PositionScale.x, tree.m_Row.PositionScale.z), glm::vec2(64)), 16.0f);
        };
        check(*Field(0.5f), true);
        check(*Field(0.9f), false);
        TArray<f32> slope;
        for (u32 z = 0; z < 65; ++z)
            for (u32 x = 0; x < 65; ++x)
                slope.Add(static_cast<f32>(x) * 0.01f);
        check(*TerrainData::FromCPUHeights(65, std::move(slope)), false);
    }

    TEST(Forest, TransactionReplacementCutsThirtyMetresAndUndoRestoresEveryCrown)
    {
        auto field = Field(0.5f);
        TArray<FoliageLayer> layers;
        layers.Add(Species());
        const auto bake = [&]()
        {
            ForestPlacements trees;
            trees.Add(Place(*field, layers[0], {}));
            return ForestImage::FromTrees(kSize, glm::vec2(kExtent), layers, trees, field->GetForestClearings());
        };
        const auto before = bake();
        const std::array cuts{ ForestCorridor{ { 64, 0 }, { 64, 128 }, 30 } };
        ASSERT_TRUE(field->SetForestClearings(cuts));
        const auto revision = field->GetClearingRevision();
        EXPECT_TRUE(field->SetForestClearings(field->GetForestClearings()));
        auto bad = cuts;
        bad[0].Width = std::numeric_limits<f32>::infinity();
        EXPECT_FALSE(field->SetForestClearings(bad));
        EXPECT_EQ(field->GetClearingRevision(), revision);
        ASSERT_EQ(field->GetForestClearings().size(), 1u);
        const auto trees = Place(*field, layers[0], {});
        ASSERT_GT(trees.Num(), 500);
        for (const auto& tree : trees)
            EXPECT_GT(std::abs(tree.m_Row.PositionScale.x - 64.0f), 15.0f);
        const auto after = bake();
        const auto distant = ForestImage::FromHabitat(kSize, *field, {}, { kExtent, kExtent, 1500 }, layers, {}, field->GetForestClearings());
        u32 removed = 0;
        for (u32 z = 0; z < kSize; ++z)
        {
            for (u32 x = 49; x < 79; ++x)
            {
                removed += Cover(before, x, z) > 0;
                EXPECT_EQ(Cover(after, x, z), 0);
                EXPECT_EQ(Cover(distant, x, z), 0);
            }
            EXPECT_GT(Cover(distant, 48, z), 0);
            EXPECT_GT(Cover(distant, 79, z), 0);
            EXPECT_EQ(Cover(before, 12, z), Cover(after, 12, z));
        }
        EXPECT_GT(removed, 2500u);
        ASSERT_TRUE(field->SetForestClearings({}));
        EXPECT_GT(field->GetClearingRevision(), revision);
        EXPECT_TRUE(bake().Pixels == before.Pixels);
    }

    TEST(Forest, ClosedRoundEndCapsAndJunctions)
    {
        const std::array cuts{ ForestCorridor{ { 0, 0 }, { 30, 40 }, 30 },
                               ForestCorridor{ { 30, 40 }, { 30, 40 }, 40 } };
        EXPECT_TRUE(cuts[0].Contains({ -9, -12 }));
        EXPECT_FALSE(cuts[0].Contains({ -10, -12 }));
        EXPECT_TRUE(cuts[0].Contains({ 3, 29 }));
        EXPECT_FALSE(cuts[0].Contains({ 2, 29 }));
        EXPECT_TRUE(IsForestCleared(cuts, { 30, 60 }));
        EXPECT_FALSE(IsForestCleared(cuts, { 30, 61 }));
    }

    TEST(Forest, RecipeIsOptionalAndRejectsMalformedBrushes)
    {
        std::istringstream prior(R"({"Terrain":{"Heightmap":"field.png"}})");
        const auto plain = TerrainRecipe::Parse(prior, {});
        ASSERT_TRUE(plain);
        EXPECT_FALSE(plain->Forest);
        for (const char* brush : { "[2,3,0]", "[2,3]", "[2,3,1e50]", "[null,1,3]" })
        {
            std::istringstream in(std::string(R"({"Terrain":{"Heightmap":"field.png","Forest":{"PatchMetres":20,"Seed":7,"CasterDistance":100,"Openings":[)") + brush + "]}}}");
            EXPECT_FALSE(TerrainRecipe::Parse(in, {}));
        }
    }

    TEST(Forest, RuntimeIdAndForestMaskEqualityPinIdentityAndMaskEdits)
    {
        alignas(TerrainData) std::byte storage[sizeof(TerrainData)];
        auto* first = ::new (static_cast<void*>(storage)) TerrainData();
        const void* const firstAddress = first;
        const u64 firstId = first->GetRuntimeId();
        first->~TerrainData();

        auto* second = ::new (static_cast<void*>(storage)) TerrainData();
        const void* const secondAddress = second;
        const u64 secondId = second->GetRuntimeId();
        second->~TerrainData();

        EXPECT_EQ(firstAddress, secondAddress);
        EXPECT_GT(firstId, 0u);
        EXPECT_GT(secondId, firstId);

        ForestMask base{ .Seed = 7, .PatchMetres = 24.0f, .CasterDistance = 68.0f };
        base.Openings.Add(glm::vec3(10.0f, 20.0f, 15.0f));
        EXPECT_EQ(base, base);

        auto differentSeed = base;
        differentSeed.Seed = 8;
        EXPECT_FALSE(base == differentSeed);

        auto differentPatch = base;
        differentPatch.PatchMetres = 32.0f;
        EXPECT_FALSE(base == differentPatch);

        auto differentCaster = base;
        differentCaster.CasterDistance = 80.0f;
        EXPECT_FALSE(base == differentCaster);

        auto differentOpenings = base;
        differentOpenings.Openings[0].z = 16.0f;
        EXPECT_FALSE(base == differentOpenings);

        ForestMask plusZero{ .Seed = 1, .PatchMetres = 0.0f, .CasterDistance = 0.0f };
        ForestMask minusZero{ .Seed = 1, .PatchMetres = -0.0f, .CasterDistance = 0.0f };
        EXPECT_FALSE(plusZero == minusZero);

        EXPECT_FALSE(Field(0.5f)->SetForestMask(base));

        const auto dir = TempDir("recipe-mask");
        TArray<u8> pixels;
        pixels.Init(128u, 257u * 257u);
        ASSERT_NE(stbi_write_png((dir / "centre.png").string().c_str(), 257, 257, 1, pixels.GetData(), 257), 0);
        const auto recipePath = dir / "local.terrain.json";
        std::ofstream(recipePath) << R"({"Terrain":{"Heightmap":"centre.png","Forest":{"PatchMetres":20,"Seed":7,"CasterDistance":68,"Openings":[]}}})";
        auto resident = TerrainData::LoadResident(recipePath);
        ASSERT_TRUE(resident && resident->GetRecipe() && resident->GetRecipe()->Forest);

        const u64 idBefore = resident->GetRuntimeId();
        const u64 revBefore = resident->GetHeightRevision();
        const auto originalMask = *resident->GetRecipe()->Forest;

        auto invalidMask = base;
        invalidMask.PatchMetres = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FALSE(resident->SetForestMask(invalidMask));
        ASSERT_TRUE(resident->GetRecipe()->Forest.has_value());
        EXPECT_EQ(*resident->GetRecipe()->Forest, originalMask);

        ASSERT_TRUE(resident->SetForestMask(base));
        EXPECT_EQ(resident->GetRuntimeId(), idBefore);
        EXPECT_EQ(resident->GetHeightRevision(), revBefore);
        ASSERT_TRUE(resident->GetRecipe()->Forest.has_value());
        EXPECT_EQ(*resident->GetRecipe()->Forest, base);
    }

    TEST(Forest, PlacementVariesTreeTintAndCanopyResolvesTexturedCrownColor)
    {
        auto field = Field(0.5f);
        auto layer = Species();
        layer.BaseColor = glm::vec3(1.0f, 1.0f, 1.0f);

        const auto forestA = Place(*field, layer, ForestMask{ .Seed = 7, .PatchMetres = 20.0f });
        const auto forestB = Place(*field, layer, ForestMask{ .Seed = 7, .PatchMetres = 20.0f });
        ASSERT_GT(forestA.Num(), 50);
        ASSERT_EQ(forestA.Num(), forestB.Num());

        f32 minG = std::numeric_limits<f32>::max();
        f32 maxG = std::numeric_limits<f32>::lowest();
        for (i32 i = 0; i < forestA.Num(); ++i)
        {
            EXPECT_EQ(forestA[i].m_Row.ColorAlpha, forestB[i].m_Row.ColorAlpha);
            minG = std::min(minG, forestA[i].m_Row.ColorAlpha.g);
            maxG = std::max(maxG, forestA[i].m_Row.ColorAlpha.g);
        }
        EXPECT_GT(maxG - minG, 0.1f);

        // Without a ForestMask (non-forest foliage), placement preserves BaseColor verbatim.
        auto plainSnapshot = FoliagePlacement::SnapshotMasks(nullptr, field.get());
        TArray<FoliagePlacement::Placement> plain;
        FoliagePlacement::GenerateLayer(layer, 0, field->GetHeightData(), field->GetResolution(),
                                        plainSnapshot, kExtent, kExtent, 1500.0f, plain);
        ASSERT_GT(plain.Num(), 50);
        for (const auto& plant : plain)
            EXPECT_EQ(glm::vec3(plant.m_Row.ColorAlpha), layer.BaseColor);

        // ForestCanopy resolves foliage texture color from an OBJ's mtllib so BaseColor=(1,1,1)
        // textured conifers bake evergreen crowns instead of white blobs.
        const auto dir = TempDir("canopy-textured-crown");
        std::array<u8, 4 * 4 * 4> bough{};
        for (sizet i = 0; i < 16; ++i)
        {
            bough[i * 4 + 0] = 48;
            bough[i * 4 + 1] = 112;
            bough[i * 4 + 2] = 56;
            bough[i * 4 + 3] = 255;
        }
        ASSERT_NE(stbi_write_png((dir / "SpruceBough.png").string().c_str(), 4, 4, 4, bough.data(), 16), 0);
        std::ofstream(dir / "Conifers.mtl") << "newmtl SpruceFoliage\nmap_Kd SpruceBough.png\n";
        const auto objPath = dir / "Spruce.obj";
        std::ofstream(objPath) << "mtllib Conifers.mtl\nusemtl SpruceFoliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";

        TArray<FoliageLayer> layers;
        layer.MeshPath = objPath.string();
        layers.Add(layer);
        ForestPlacements trees;
        trees.Add(forestA);
        const auto image = ForestImage::FromTrees(kSize, glm::vec2(kExtent), layers, trees, {});
        ASSERT_EQ(image.Size, kSize);

        u64 opaqueCount = 0;
        u64 rSum = 0;
        u64 gSum = 0;
        u64 bSum = 0;
        for (i32 i = 0; i + 3 < image.Pixels.Num(); i += 4)
        {
            if (image.Pixels[i + 3] > 160)
            {
                ++opaqueCount;
                rSum += image.Pixels[i + 0];
                gSum += image.Pixels[i + 1];
                bSum += image.Pixels[i + 2];
            }
        }
        ASSERT_GT(opaqueCount, 100u);
        const f64 meanR = static_cast<f64>(rSum) / static_cast<f64>(opaqueCount);
        const f64 meanG = static_cast<f64>(gSum) / static_cast<f64>(opaqueCount);
        const f64 meanB = static_cast<f64>(bSum) / static_cast<f64>(opaqueCount);
        EXPECT_GT(meanG, meanR + 20.0);
        EXPECT_GT(meanG, meanB + 15.0);
        EXPECT_LT(meanR, 140.0);
    }
} // namespace OloEngine::Tests
