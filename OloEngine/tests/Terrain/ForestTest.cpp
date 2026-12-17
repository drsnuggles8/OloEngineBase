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

    TEST(Forest, CanopyRespectsObjUsemtlAlphaCutoffAndSunIndependence)
    {
        const auto dir = TempDir("canopy-usemtl-cutoff-sun");

        auto writeSolidPng = [&](const std::string& name, u8 r, u8 g, u8 b, u8 a)
        {
            std::array<u8, 4 * 4 * 4> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = a;
            }
            ASSERT_NE(stbi_write_png((dir / name).string().c_str(), 4, 4, 4, px.data(), 16), 0);
        };

        writeSolidPng("Bark.png", 90, 60, 40, 255);
        writeSolidPng("SpruceBough.png", 30, 170, 45, 255);
        writeSolidPng("LarchBough.png", 210, 165, 35, 255);
        writeSolidPng("PineBough.png", 35, 80, 195, 255);

        std::ofstream(dir / "Conifers.mtl")
            << "newmtl Bark\nmap_Kd Bark.png\n"
            << "newmtl SpruceFoliage\nmap_Kd SpruceBough.png\n"
            << "newmtl LarchFoliage\nmap_Kd LarchBough.png\n"
            << "newmtl PineFoliage\nmap_Kd PineBough.png\n";

        auto writeObj = [&](const std::string& name, const std::string& foliageMat)
        {
            const auto path = dir / name;
            std::ofstream(path)
                << "mtllib Conifers.mtl\n"
                << "usemtl Bark\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"
                << "usemtl " << foliageMat << "\nv 0 1 0\nv 1 1 0\nv 0 2 0\nf 4 5 6\n";
            return path;
        };

        const auto spruceObj = writeObj("Spruce.obj", "SpruceFoliage");
        const auto larchObj = writeObj("Larch.obj", "LarchFoliage");
        const auto pineObj = writeObj("Pine.obj", "PineFoliage");

        auto bakeSingleTree = [&](const std::filesystem::path& meshPath, f32 alphaCutoff)
        {
            TArray<FoliageLayer> layers;
            auto layer = Species();
            layer.BaseColor = glm::vec3(1.0f);
            layer.AlphaCutoff = alphaCutoff;
            layer.MeshPath = meshPath.string();
            layers.Add(layer);

            FoliagePlacement::Placement p{};
            p.m_Row.PositionScale = glm::vec4(64.0f, 0.0f, 64.0f, 1.5f);
            p.m_Row.RotationHeight = glm::vec4(0.0f, 24.0f, 0.0f, 0.0f);
            p.m_Row.ColorAlpha = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
            TArray<FoliagePlacement::Placement> single;
            single.Add(p);
            ForestPlacements trees;
            trees.Add(std::move(single));
            return ForestImage::FromTrees(kSize, glm::vec2(kExtent), layers, trees, {});
        };

        auto meanOpaqueRgb = [](const ForestImage& img)
        {
            glm::dvec3 sum(0.0);
            u64 count = 0;
            for (i32 i = 0; i + 3 < img.Pixels.Num(); i += 4)
            {
                if (img.Pixels[i + 3] > 180)
                {
                    sum.r += img.Pixels[i + 0];
                    sum.g += img.Pixels[i + 1];
                    sum.b += img.Pixels[i + 2];
                    ++count;
                }
            }
            EXPECT_GT(count, 20u);
            return count > 0 ? sum / static_cast<f64>(count) : glm::dvec3(0.0);
        };

        // 1. Shared Conifers.mtl must resolve each species's own usemtl texture.
        const auto spruceMean = meanOpaqueRgb(bakeSingleTree(spruceObj, 0.5f));
        const auto larchMean = meanOpaqueRgb(bakeSingleTree(larchObj, 0.5f));
        const auto pineMean = meanOpaqueRgb(bakeSingleTree(pineObj, 0.5f));
        EXPECT_GT(spruceMean.g, spruceMean.r + 30.0);
        EXPECT_GT(spruceMean.g, spruceMean.b + 25.0);
        EXPECT_GT(larchMean.r, larchMean.b + 40.0);
        EXPECT_GT(larchMean.g, larchMean.b + 20.0);
        EXPECT_GT(pineMean.b, pineMean.r + 30.0);
        EXPECT_GT(pineMean.b, pineMean.g + 25.0);

        // 2. Alpha 127 (127/255 < 0.5) must be excluded at AlphaCutoff = 0.5,
        // while alpha 128 (128/255 >= 0.5) is kept.
        std::array<u8, 2 * 1 * 4> cutoffPx{
            255, 0, 0, 127,
            0, 210, 0, 128
        };
        ASSERT_NE(stbi_write_png((dir / "CutoffBough.png").string().c_str(), 2, 1, 4, cutoffPx.data(), 8), 0);
        std::ofstream(dir / "Cutoff.mtl") << "newmtl CutoffFoliage\nmap_Kd CutoffBough.png\n";
        const auto cutoffObj = dir / "Cutoff.obj";
        std::ofstream(cutoffObj) << "mtllib Cutoff.mtl\nusemtl CutoffFoliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        const auto cutoffMean = meanOpaqueRgb(bakeSingleTree(cutoffObj, 0.5f));
        EXPECT_LT(cutoffMean.r, 2.0);
        EXPECT_GT(cutoffMean.g, 60.0);

        // 3. Baked canopy must be sun-independent: no directional shadow offset
        // outside the crown and symmetric luminance across opposite quadrants.
        const auto crownImg = bakeSingleTree(spruceObj, 0.5f);
        constexpr f32 kRadius = 0.31f * 1.5f * 24.0f;
        u32 outsideNonZero = 0;
        f64 sumPosXZ = 0.0, sumNegXZ = 0.0;
        u32 countPosXZ = 0, countNegXZ = 0;
        for (u32 z = 0; z < kSize; ++z)
        {
            for (u32 x = 0; x < kSize; ++x)
            {
                const glm::vec2 delta = (glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) + 0.5f) - glm::vec2(64.0f);
                const f32 dist = glm::length(delta);
                const u8* px = crownImg.Pixels.GetData() + (z * kSize + x) * 4u;
                if (dist > kRadius * 1.30f && px[3] > 0)
                    ++outsideNonZero;
                if (dist < kRadius * 0.85f && px[3] > 180)
                {
                    if (delta.x > 0.5f && delta.y > 0.5f)
                    {
                        sumPosXZ += px[1];
                        ++countPosXZ;
                    }
                    else if (delta.x < -0.5f && delta.y < -0.5f)
                    {
                        sumNegXZ += px[1];
                        ++countNegXZ;
                    }
                }
            }
        }
        EXPECT_EQ(outsideNonZero, 0u);
        ASSERT_GT(countPosXZ, 5u);
        ASSERT_GT(countNegXZ, 5u);
        EXPECT_NEAR(sumPosXZ / static_cast<f64>(countPosXZ), sumNegXZ / static_cast<f64>(countNegXZ), 5.0);
    }
} // namespace OloEngine::Tests
