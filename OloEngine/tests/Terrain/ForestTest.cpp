// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "../TestTempDir.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainTile.h"
#include "TestPaths.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <sstream>
#include <string>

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

    TEST(Forest, ALayerOutsideTheStandIgnoresItsMapAndItsTones)
    {
        ForestMask mask;
        mask.Openings.Add(glm::vec3(64, 64, 20));
        const auto field = Field(0.2f);
        FoliageLayer rock = Species();
        const auto trees = Place(*field, rock, mask);
        rock.FollowsForest = false;
        const auto rocks = Place(*field, rock, mask);
        const auto inOpening = [](const FoliagePlacement::Placement& plant)
        { return glm::distance(glm::vec2(plant.m_Row.PositionScale.x, plant.m_Row.PositionScale.z), glm::vec2(64.0f)) < 15.0f; };
        const auto toned = [&](const FoliagePlacement::Placement& plant)
        { return glm::distance(glm::vec3(plant.m_Row.ColorAlpha), rock.BaseColor) > 1e-4f; };
        EXPECT_EQ(std::ranges::count_if(trees, inOpening), 0);
        EXPECT_GT(std::ranges::count_if(trees, toned), 0);
        EXPECT_GT(std::ranges::count_if(rocks, inOpening), 20);
        EXPECT_EQ(std::ranges::count_if(rocks, toned), 0);
    }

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

    // #2093: round patches read as spots from the strategy camera. This mask runs its edges down the
    // slope, keeps the ribs wooded and breaks into groups at the tree line.
    TEST(Forest, AMaskThatFollowsTheTerrainShapesItsEdgesByTheGround)
    {
        struct Tile
        {
            TArray<f32> Heights;
            ForestGround Ground;
        };
        constexpr u32 posts = 257u;
        const auto tile = [](f32 extent, glm::vec2 origin, auto&& metres)
        {
            constexpr f32 scale = 4000.0f;
            Tile result;
            for (u32 z = 0; z < posts; ++z)
                for (u32 x = 0; x < posts; ++x)
                    result.Heights.Add(metres(origin.x + extent * static_cast<f32>(x) / (posts - 1u),
                                              origin.y + extent * static_cast<f32>(z) / (posts - 1u)) /
                                       scale);
            result.Ground = { .Heights = { result.Heights.GetData(), static_cast<sizet>(result.Heights.Num()) },
                              .Resolution = posts,
                              .Origin = origin,
                              .Size = { extent, extent, scale } };
            return result;
        };
        ForestMask mask{ .Seed = 1734, .PatchMetres = 340.0f, .FollowsTerrain = true };
        ASSERT_TRUE(mask.IsValid());
        ForestMask round = mask;
        round.FollowsTerrain = false;

        // On a slope the forest changes slower downhill (+X) than across; on flat ground there is no such way.
        const auto change = [&](const ForestGround& ground, glm::vec2 step)
        {
            f64 sum = 0.0;
            for (f32 z = 400.0f; z < 3600.0f; z += 23.0f)
                for (f32 x = 400.0f; x < 3600.0f; x += 23.0f)
                    sum += std::abs(mask.At(glm::vec2(x, z) + step, ground).Field - mask.At({ x, z }, ground).Field);
            return sum;
        };
        const auto slope = tile(4000.0f, {}, [](f32 x, f32)
                                { return 0.6f * x; });
        EXPECT_LT(change(slope.Ground, { 150.0f, 0.0f }), 0.8 * change(slope.Ground, { 0.0f, 150.0f }));
        EXPECT_GT(change({}, { 150.0f, 0.0f }), 0.9 * change({}, { 0.0f, 150.0f }));

        // Halfway to the tree line about as many trees stand as in the round patches, but in groups:
        // most places are full or empty instead of all being half.
        f64 grouped = 0.0;
        f64 even = 0.0;
        u32 partial = 0;
        u32 evenPartial = 0;
        u32 places = 0;
        const auto between = [](f32 share)
        { return share > 0.05f && share < 0.95f ? 1u : 0u; };
        for (f32 z = 5.0f; z < 4000.0f; z += 17.0f)
            for (f32 x = 5.0f; x < 4000.0f; x += 17.0f)
            {
                const f32 share = mask.At({ x, z }, slope.Ground).Share(0.5f);
                const f32 evenShare = round.At({ x, z }).Share(0.5f);
                grouped += share;
                even += evenShare;
                partial += between(share);
                evenPartial += between(evenShare);
                ++places;
            }
        EXPECT_NEAR(grouped / places, even / places, 0.08);
        EXPECT_LT(partial * 2u, evenPartial);
        EXPECT_FLOAT_EQ(mask.At({ 700.0f, 900.0f }, slope.Ground).Share(0.0f), 0.0f);

        // The ribs of a fluted slope carry more trees than its gullies.
        const auto fluted = tile(4000.0f, {}, [](f32 x, f32 z)
                                 { return 400.0f + 0.6f * x + 15.0f * std::cos(z * glm::two_pi<f32>() / 200.0f); });
        f64 ribs = 0.0;
        f64 gullies = 0.0;
        for (f32 z = 400.0f; z < 3600.0f; z += 200.0f)
            for (f32 x = 400.0f; x < 3600.0f; x += 11.0f)
            {
                ribs += mask.Weight({ x, z }, fluted.Ground);
                gullies += mask.Weight({ x, z + 100.0f }, fluted.Ground);
            }
        EXPECT_GT(ribs, 1.2 * gullies);

        // Two tiles agree along the edge they share, each with its own half of the ground.
        const auto hills = [](f32 x, f32 z)
        { return 700.0f + 200.0f * std::sin(x / 310.0f) * std::cos(z / 270.0f) + 0.2f * x; };
        const auto west = tile(2000.0f, {}, hills);
        const auto east = tile(2000.0f, { 2000.0f, 0.0f }, hills);
        for (f32 z = 0.0f; z <= 2000.0f; z += 7.0f)
            ASSERT_NEAR(mask.At({ 2000.0f, z }, west.Ground).Field, mask.At({ 2000.0f, z }, east.Ground).Field, 0.04f) << z;

        // An opening is clear in the whole painted circle and uneven only outside it.
        mask.Openings.Add(glm::vec3(2000.0f, 2000.0f, 150.0f));
        u32 uneven = 0;
        for (f32 angle = 0.0f; angle < glm::two_pi<f32>(); angle += 0.05f)
            for (f32 distance = 0.0f; distance < 300.0f; distance += 3.0f)
            {
                const f32 open = mask.At(glm::vec2(2000.0f) + distance * glm::vec2(std::cos(angle), std::sin(angle))).Open;
                if (distance <= 120.0f)
                    ASSERT_FLOAT_EQ(open, 0.0f) << angle << ' ' << distance;
                if (distance > 225.0f)
                    ASSERT_FLOAT_EQ(open, 1.0f) << angle << ' ' << distance;
                uneven += distance > 150.0f && open < 1.0f;
            }
        EXPECT_GT(uneven, 0u);

        // Without patches there is no edge to shape.
        mask.PatchMetres = 0.0f;
        EXPECT_FALSE(mask.IsValid());
        // The round mask is what it was.
        EXPECT_FLOAT_EQ(round.Weight({ 1234.0f, 567.0f }),
                        glm::smoothstep(0.26f, 0.54f, FoliagePlacement::ClumpField(1234.0f, 567.0f, 340.0f, 1734u)));
    }

    // A graded piste must not move the trees around it, so the mask reads the ground of the recipe.
    TEST(Forest, AMaskThatFollowsTheTerrainReadsTheAuthoredGround)
    {
        const auto dir = TempDir("recipe-follows");
        TArray<u8> pixels;
        for (u32 z = 0; z < 257u; ++z)
            for (u32 x = 0; x < 257u; ++x)
                pixels.Add(static_cast<u8>(x / 2u + 32u));
        ASSERT_NE(stbi_write_png((dir / "centre.png").string().c_str(), 257, 257, 1, pixels.GetData(), 257), 0);
        const auto path = dir / "local.terrain.json";
        const auto write = [&](std::string_view follows)
        {
            std::ofstream(path) << R"({"Terrain":{"Heightmap":"centre.png","Forest":{"PatchMetres":20,"Seed":7,"CasterDistance":68,)"
                                << follows << R"("Openings":[]}}})";
        };
        write("");
        auto plain = TerrainRecipe::Read(path);
        ASSERT_TRUE(plain && plain->Forest);
        EXPECT_FALSE(plain->Forest->FollowsTerrain);
        write(R"("FollowsTerrain":"yes",)");
        EXPECT_FALSE(TerrainRecipe::Read(path));
        write(R"("FollowsTerrain":true,)");
        auto field = TerrainData::LoadResident(path);
        ASSERT_TRUE(field && field->GetRecipe() && field->GetRecipe()->Forest);
        EXPECT_TRUE(field->GetRecipe()->Forest->FollowsTerrain);
        EXPECT_FALSE(*field->GetRecipe()->Forest == *plain->Forest);
        ASSERT_EQ(field->GetForestGroundResolution(), 257u);

        const auto before = FoliagePlacement::SnapshotMasks(nullptr, field.get());
        ASSERT_EQ(before.Ground.Num(), 257 * 257);
        TArray<f32> flat;
        flat.Init(0.5f, 40 * 40);
        ASSERT_TRUE(field->ReplaceRegion(100, 100, 40, 40, { flat.GetData(), static_cast<sizet>(flat.Num()) }));
        const auto after = FoliagePlacement::SnapshotMasks(nullptr, field.get());
        ASSERT_EQ(after.Ground.Num(), before.Ground.Num());
        EXPECT_EQ(std::memcmp(after.Ground.GetData(), before.Ground.GetData(), static_cast<sizet>(before.Ground.Num()) * sizeof(f32)), 0);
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
            EXPECT_TRUE(Math::BitwiseEqual(forestA[i].m_Row.ColorAlpha, forestB[i].m_Row.ColorAlpha));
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
        {
            EXPECT_FLOAT_EQ(plant.m_Row.ColorAlpha.r, layer.BaseColor.r);
            EXPECT_FLOAT_EQ(plant.m_Row.ColorAlpha.g, layer.BaseColor.g);
            EXPECT_FLOAT_EQ(plant.m_Row.ColorAlpha.b, layer.BaseColor.b);
        }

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

        // A glTF tree with the same needles bakes the same far forest. Its bark comes first
        // and must not colour the crown, and its image name is percent-encoded.
        std::array<u8, 4 * 4 * 4> bark{};
        for (sizet i = 0; i < bark.size(); ++i)
            bark[i] = i % 4 == 0 || i % 4 == 3 ? 255 : 10;
        ASSERT_NE(stbi_write_png((dir / "Bark.png").string().c_str(), 4, 4, 4, bark.data(), 16), 0);
        std::filesystem::copy_file(dir / "SpruceBough.png", dir / "Spruce Bough.png", std::filesystem::copy_options::overwrite_existing);
        const auto gltfPath = dir / "Spruce.gltf";
        std::ofstream(gltfPath) << R"({"asset":{"version":"2.0"},
            "images":[{"uri":"Bark.png"},{"uri":"Spruce%20Bough.png"}],
            "textures":[{"source":0},{"source":1}],
            "materials":[{"name":"Bark","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},
                         {"name":"SpruceFoliage","pbrMetallicRoughness":{"baseColorTexture":{"index":1}}}],
            "meshes":[{"primitives":[{"attributes":{},"material":0},{"attributes":{},"material":1}]}]})";
        layers[0].MeshPath = gltfPath.string();
        const auto gltfImage = ForestImage::FromTrees(kSize, glm::vec2(kExtent), layers, trees, {});
        ASSERT_EQ(gltfImage.Pixels.Num(), image.Pixels.Num());
        EXPECT_TRUE(std::ranges::equal(gltfImage.Pixels, image.Pixels)) << "the far forest reads another colour from glTF";

        // Bark and needles on one map, as a tree with a single atlas has them: the crown
        // takes the half its own triangles lie on.
        std::array<u8, 8 * 4 * 4> atlas{};
        for (sizet i = 0; i < 32; ++i)
        {
            const bool needles = i % 8 >= 4;
            const std::array<u8, 4> texel = needles ? std::array<u8, 4>{ 40, 160, 50, 255 } : std::array<u8, 4>{ 250, 20, 220, 255 };
            std::ranges::copy(texel, atlas.begin() + static_cast<std::ptrdiff_t>(i * 4));
        }
        ASSERT_NE(stbi_write_png((dir / "Atlas.png").string().c_str(), 8, 4, 4, atlas.data(), 32), 0);
        const std::array<f32, 15> geometry{ 0, 0, 0, 0, 0, 1, 1, 0, 0, 0.55f, 0.1f, 0.55f, 0.9f, 0.95f, 0.1f };
        const std::array<u16, 3> corners{ 0, 1, 2 };
        // The same map coordinates as normalized shorts.
        const std::array<u16, 6> shares{ 36044, 6554, 36044, 58982, 62258, 6554 };
        std::ofstream buffer(dir / "Atlas.bin", std::ios::binary);
        buffer.write(reinterpret_cast<const char*>(geometry.data()), sizeof(geometry));
        buffer.write(reinterpret_cast<const char*>(corners.data()), sizeof(corners));
        buffer.write(reinterpret_cast<const char*>(shares.data()), sizeof(shares));
        buffer.close();
        const auto atlasMesh = [&](const char* name, const char* attributes)
        {
            std::ofstream(dir / name) << R"({"asset":{"version":"2.0"},"images":[{"uri":"Atlas.png"}],"textures":[{"source":0}],
                "buffers":[{"uri":"Atlas.bin","byteLength":78}],
                "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24},{"buffer":0,"byteOffset":60,"byteLength":6},
                               {"buffer":0,"byteOffset":66,"byteLength":12}],
                "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},
                             {"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"},
                             {"bufferView":3,"componentType":5123,"normalized":true,"count":3,"type":"VEC2"}],
                "materials":[{"name":"SpruceFoliage","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
                "meshes":[{"primitives":[{"material":0,"attributes":)"
                                      << attributes << "}]}]}";
            layers[0].MeshPath = (dir / name).string();
            const auto drawn = ForestImage::FromTrees(kSize, glm::vec2(kExtent), layers, trees, {});
            glm::uvec3 sum(0);
            for (i32 i = 0; i + 3 < drawn.Pixels.Num(); i += 4)
                sum += glm::uvec3(drawn.Pixels[i], drawn.Pixels[i + 1], drawn.Pixels[i + 2]);
            return sum;
        };
        const auto needlesOnly = atlasMesh("Atlas.gltf", R"({"POSITION":0,"TEXCOORD_0":1},"indices":2)");
        EXPECT_GT(needlesOnly.g, 5u * needlesOnly.r) << "bark on the shared map tints the far forest";
        const auto normalized = atlasMesh("AtlasNormalized.gltf", R"({"POSITION":0,"TEXCOORD_0":3},"indices":2)");
        EXPECT_GT(normalized.g, 5u * normalized.r) << "normalized map coordinates are read as texel counts";
        const auto wholeMap = atlasMesh("AtlasNoGeometry.gltf", "{}");
        EXPECT_GT(wholeMap.r, wholeMap.g) << "the control reads the whole map";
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

        // 4. A decoded foliage PNG where zero texels survive AlphaCutoff (all alpha = 127 at cutoff 0.5)
        // must contribute zero coverage in BOTH FromTrees and FromHabitat (matching near-shader discard),
        // while an untextured layer still uses BaseColor.
        writeSolidPng("AllRejected.png", 255, 255, 255, 127);
        std::ofstream(dir / "AllRejected.mtl") << "newmtl EmptyFoliage\nmap_Kd AllRejected.png\n";
        const auto rejectedObj = dir / "AllRejected.obj";
        std::ofstream(rejectedObj) << "mtllib AllRejected.mtl\nusemtl EmptyFoliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        const auto rejectedTreesImg = bakeSingleTree(rejectedObj, 0.5f);
        ASSERT_EQ(rejectedTreesImg.Size, kSize);
        ASSERT_EQ(rejectedTreesImg.Pixels.Num(), static_cast<i32>(kSize * kSize * 4u));
        u32 rejectedTreeAlpha = 0;
        for (i32 i = 3; i < rejectedTreesImg.Pixels.Num(); i += 4)
            rejectedTreeAlpha += rejectedTreesImg.Pixels[i];
        EXPECT_EQ(rejectedTreeAlpha, 0u);

        auto flatTile = Field(0.5f);
        TArray<FoliageLayer> rejectedLayers;
        auto rejectedLayer = Species();
        rejectedLayer.BaseColor = glm::vec3(1.0f);
        rejectedLayer.AlphaCutoff = 0.5f;
        rejectedLayer.MeshPath = rejectedObj.string();
        rejectedLayers.Add(rejectedLayer);
        const ForestMask uniformMask{ .Seed = 7, .PatchMetres = 0.0f };
        const auto rejectedHabitat = ForestImage::FromHabitat(32, *flatTile, glm::vec2(0.0f),
                                                              glm::vec3(kExtent, kExtent, 1500.0f),
                                                              rejectedLayers, uniformMask, {});
        ASSERT_EQ(rejectedHabitat.Size, 32u);
        ASSERT_EQ(rejectedHabitat.Pixels.Num(), 32 * 32 * 4);
        u32 rejectedHabitatAlpha = 0;
        for (i32 i = 3; i < rejectedHabitat.Pixels.Num(); i += 4)
            rejectedHabitatAlpha += rejectedHabitat.Pixels[i];
        EXPECT_EQ(rejectedHabitatAlpha, 0u);

        // Untextured layer (empty MeshPath and empty AlbedoPath) retains BaseColor fallback in FromHabitat.
        TArray<FoliageLayer> untexturedLayers;
        auto untexturedLayer = Species();
        untexturedLayer.BaseColor = glm::vec3(0.15f, 0.72f, 0.20f);
        untexturedLayer.MeshPath = {};
        untexturedLayer.AlbedoPath = {};
        untexturedLayers.Add(untexturedLayer);
        const auto untexturedHabitat = ForestImage::FromHabitat(16, *flatTile, glm::vec2(0.0f),
                                                                glm::vec3(kExtent, kExtent, 1500.0f),
                                                                untexturedLayers, uniformMask, {});
        ASSERT_EQ(untexturedHabitat.Size, 16u);
        ASSERT_EQ(untexturedHabitat.Pixels.Num(), 16 * 16 * 4);
        const i32 centerOff = static_cast<i32>((8u * 16u + 8u) * 4u);
        EXPECT_GT(untexturedHabitat.Pixels[centerOff + 3], 0u);
        EXPECT_GT(untexturedHabitat.Pixels[centerOff + 1], untexturedHabitat.Pixels[centerOff + 0] + 20u);

        // 5. FromHabitat's analytical crown area factor matches the empirical integral of FromTrees's
        // isolated scalloped crown footprint (within 3% discretization tolerance).
        constexpr f32 kSingleRadius = 0.31f * 1.5f * 24.0f;
        f64 empiricalArea = 0.0;
        for (u32 z = 0; z < kSize; ++z)
            for (u32 x = 0; x < kSize; ++x)
                empiricalArea +=
                    static_cast<f64>(crownImg.Pixels[static_cast<i32>((z * kSize + x) * 4u + 3u)]) / 255.0;
        const f64 empiricalAreaFactor = empiricalArea / (static_cast<f64>(kSingleRadius) * kSingleRadius);

        TArray<FoliageLayer> singleSpecLayers;
        auto specLayer = Species();
        specLayer.Density = 0.01f;
        specLayer.MinHeight = 16.0f;
        specLayer.MaxHeight = 16.0f;
        specLayer.MinScale = 1.0f;
        specLayer.MaxScale = 1.0f;
        ASSERT_FLOAT_EQ(FoliagePlacement::HabitatSuitability(specLayer, 0.5f * 1500.0f, 0.5f, 1.0f), 1.0f);
        singleSpecLayers.Add(specLayer);
        const auto habitatSample = ForestImage::FromHabitat(16, *flatTile, glm::vec2(0.0f),
                                                            glm::vec3(kExtent, kExtent, 1500.0f),
                                                            singleSpecLayers, uniformMask, {});
        const f64 habitatAlpha =
            static_cast<f64>(habitatSample.Pixels[static_cast<i32>((8u * 16u + 8u) * 4u + 3u)]) / 255.0;
        const f64 rMean = 0.31 * 16.0;
        const f64 expectedHabitatAlpha = 1.0 - std::exp(-0.01 * empiricalAreaFactor * rMean * rMean);
        EXPECT_NEAR(habitatAlpha, expectedHabitatAlpha, 0.02);
    }

    // Two fades that cross leave a gap. Snow shone through this one as a grey ring round the
    // camera, where the single trees end and the forest goes on as a colour of the ground.
    TEST(Forest, TheForestStaysClosedWhereItsTreesBecomeAColour)
    {
        std::ifstream in(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders/include/TerrainLayerSampling.glsl");
        const std::string shader((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        ASSERT_NE(shader.find("pow(1.0 - smoothstep(u_TerrainMacroParams.y, u_TerrainMacroParams.z, viewDistance), 1.8)"), std::string::npos);
        ASSERT_NE(shader.find("(1.0 - trees) / max(1.0 - trees * cover, 1e-4)"), std::string::npos);

        // The start valley's spruces.
        const FoliageLod::Params lod = FoliageLod::Sanitise({ .Enabled = true, .SolidFade = true, .Start = 550.0f, .End = 2600.0f, .MinFraction = 0.30f, .FadeFraction = 0.15f, .MaxScale = 1.25f });
        constexpr f32 kFadeStart = 2200.0f;
        constexpr f32 kViewDistance = 3000.0f;
        // The share of the layer's area its trees cover: each one is drawn at `share` of its size.
        const auto trees = [&](f32 distance)
        {
            constexpr u32 kPlants = 4096;
            const f32 size = FoliageLod::EvaluateDensity(lod, 0.0f, distance).ScaleCompensation;
            f32 area = 0.0f;
            for (u32 i = 0; i < kPlants; ++i)
            {
                const f32 share = FoliageLod::SolidShare(lod, (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kPlants), distance, kFadeStart, kViewDistance);
                area += share * share;
            }
            return area * size * size / static_cast<f32>(kPlants);
        };
        const f32 before = trees(kFadeStart);
        for (const f32 forest : { 0.5f, 0.8f, 0.95f })
        {
            for (f32 distance = kFadeStart; distance <= kViewDistance; distance += 50.0f)
            {
                const f32 drawn = trees(distance) / before;
                const f32 assumed = ForestCanopy::TreesLeft({ kFadeStart, kViewDistance }, distance);
                const f32 colour = (1.0f - assumed) / std::max(1.0f - assumed * forest, 1e-4f);
                const f32 cover = 1.0f - (1.0f - drawn * forest) * (1.0f - colour * forest);
                EXPECT_NEAR(cover / forest, 1.0f, 0.06f) << "at " << distance << " m in a forest that covers " << forest;
            }
        }
    }

    // The start valley draws its rock to 3500 m and its spruces to 3000 m.
    TEST(Forest, RockSeenFartherThanTheTreesLeavesTheirHandOverAlone)
    {
        TArray<FoliageLayer> layers;
        layers.Add(Species());
        layers[0].FadeStartDistance = 2200.0f;
        layers[0].ViewDistance = 3000.0f;
        FoliageLayer rock = Species();
        rock.FollowsForest = false;
        rock.FadeStartDistance = 3010.0f;
        rock.ViewDistance = 3500.0f;
        layers.Add(rock);
        const TArray<FoliageLayer> alone{ layers[0] };
        const glm::vec2 trees = ForestCanopy::FitHandover(alone, 0.0f);
        EXPECT_GT(trees.x, 1000.0f);
        EXPECT_LT(trees.y, 3400.0f);
        EXPECT_EQ(ForestCanopy::FitHandover(layers, 0.0f), trees);
        // Nor has the grass around the camera, however dense.
        FoliageLayer grass = Species();
        grass.CoverRadius = 80.0f;
        grass.Density = 16.0f;
        grass.FadeStartDistance = 55.0f;
        grass.ViewDistance = 80.0f;
        layers.Add(grass);
        EXPECT_EQ(ForestCanopy::FitHandover(layers, 0.0f), trees);
        // The control: a layer of the forest does count.
        layers[1].FollowsForest = true;
        EXPECT_GT(ForestCanopy::FitHandover(layers, 0.0f).y, trees.y + 100.0f);
    }

    TEST(Forest, CanopyReliefRampsSmoothlyAndTransformsByNormalMatrix)
    {
        // Contract check: pin the exact GLSL expressions in TerrainLayerSampling.glsl that ramp
        // canopy relief from the 0.01 cutoff and transform UV-space gradients through normalMatrix,
        // and verify both terrain shaders pass terrainNormalMatrix to oloTerrainApplyMacroMap.
        const auto shaderRoot = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders";
        auto readText = [](const std::filesystem::path& path)
        {
            std::ifstream in(path);
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        };
        auto countOccurrences = [](const std::string& haystack, std::string_view needle)
        {
            sizet count = 0;
            sizet pos = 0;
            while ((pos = haystack.find(needle, pos)) != std::string::npos)
            {
                ++count;
                pos += needle.size();
            }
            return count;
        };
        const std::string samplingSrc = readText(shaderRoot / "include/TerrainLayerSampling.glsl");
        const std::string pbrSrc = readText(shaderRoot / "Terrain_PBR.glsl");
        const std::string gbufSrc = readText(shaderRoot / "Terrain_GBuffer.glsl");
        EXPECT_EQ(countOccurrences(samplingSrc, "smoothstep(0.01, 0.25, blend) * fade"), 1u);
        EXPECT_EQ(countOccurrences(samplingSrc, "float normalScale = length(normalMatrix[1]);"), 1u);
        EXPECT_EQ(countOccurrences(samplingSrc, "normal = normalize(normal + (normalMatrix * localRelief) / normalScale);"), 1u);
        EXPECT_EQ(countOccurrences(pbrSrc, "oloTerrainApplyMacroMap(layerCoords, viewDistance, normalize(u_CameraPosition - v_WorldPos), terrainNormalMatrix,"), 1u);
        EXPECT_EQ(countOccurrences(gbufSrc, "oloTerrainApplyMacroMap(layerCoords, distance(u_CameraPosition, v_WorldPos), normalize(u_CameraPosition - v_WorldPos), terrainNormalMatrix,"), 1u);

        // Pin the exact GLSL canopy-relief math on a one-axis +U coverage ramp under
        // identity, uniform scale (0.1 and 10), and +90-degree yaw terrain normal matrices.
        auto evalCanopyNormal = [](f32 centerCov, f32 covX, f32 covZ, f32 fade, f32 blend,
                                   const glm::mat3& normalMatrix, const glm::vec3& baseNormal)
        {
            glm::vec3 n = baseNormal;
            if (blend > 0.01f)
            {
                const f32 reliefStrength = glm::smoothstep(0.01f, 0.25f, blend) * fade;
                const glm::vec3 localRelief =
                    glm::vec3(-(covX - centerCov), 0.0f, -(covZ - centerCov)) * reliefStrength;
                const f32 normalScale = glm::length(normalMatrix[1]);
                if (normalScale > 1e-8f)
                    n = glm::normalize(n + (normalMatrix * localRelief) / normalScale);
            }
            return n;
        };

        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        const glm::mat3 identity(1.0f);
        const glm::mat3 scale01 = glm::mat3(glm::transpose(glm::inverse(glm::scale(glm::mat4(1.0f), glm::vec3(0.1f)))));
        const glm::mat3 scale10 = glm::mat3(glm::transpose(glm::inverse(glm::scale(glm::mat4(1.0f), glm::vec3(10.0f)))));
        const glm::mat3 yaw90 = glm::mat3(glm::rotate(glm::mat4(1.0f), glm::half_pi<f32>(), up));
        const glm::mat3 yaw90Scale01 = scale01 * yaw90;

        // 1. Continuous ramp across the 0.01 cutoff (no sudden jump when crossing from 0.01 to 0.015).
        const glm::vec3 atCutoff = evalCanopyNormal(0.01f, 0.51f, 0.01f, 1.0f, 0.01f, identity, up);
        const glm::vec3 justAbove = evalCanopyNormal(0.015f, 0.515f, 0.015f, 1.0f, 0.015f, identity, up);
        EXPECT_NEAR(glm::distance(atCutoff, up), 0.0f, 1e-6f);
        EXPECT_LT(glm::distance(justAbove, up), 0.01f);

        // 2. Identity transform: +U coverage ramp tilts normal toward -X, with zero Z tilt.
        const glm::vec3 tiltedId = evalCanopyNormal(0.25f, 0.75f, 0.25f, 1.0f, 0.5f, identity, up);
        EXPECT_LT(tiltedId.x, -0.4f);
        EXPECT_NEAR(tiltedId.z, 0.0f, 1e-5f);

        // 3. Uniform terrain scale (0.1x and 10x) preserves the exact world normal direction.
        const glm::vec3 tiltedScale01 = evalCanopyNormal(0.25f, 0.75f, 0.25f, 1.0f, 0.5f, scale01, up);
        const glm::vec3 tiltedScale10 = evalCanopyNormal(0.25f, 0.75f, 0.25f, 1.0f, 0.5f, scale10, up);
        EXPECT_NEAR(glm::distance(tiltedScale01, tiltedId), 0.0f, 1e-5f);
        EXPECT_NEAR(glm::distance(tiltedScale10, tiltedId), 0.0f, 1e-5f);

        // 4. +90-degree yaw around +Y (with or without uniform scale) maps local -X relief to world +Z.
        const glm::vec3 tiltedYaw = evalCanopyNormal(0.25f, 0.75f, 0.25f, 1.0f, 0.5f, yaw90, up);
        const glm::vec3 tiltedYawScale = evalCanopyNormal(0.25f, 0.75f, 0.25f, 1.0f, 0.5f, yaw90Scale01, up);
        EXPECT_NEAR(tiltedYaw.x, 0.0f, 1e-5f);
        EXPECT_GT(tiltedYaw.z, 0.4f);
        EXPECT_NEAR(tiltedYaw.z, -tiltedId.x, 1e-5f);
        EXPECT_NEAR(glm::distance(tiltedYawScale, tiltedYaw), 0.0f, 1e-5f);
    }

    // #2265: the tiles around the play area were painted from the habitat alone, at a sixteenth of its
    // resolution. From above, the forest changed along a straight line where the play area ends.
    TEST(Forest, TheForestGoesOnAcrossTheBorderOfThePlayArea)
    {
        constexpr f32 kSide = 1200.0f;
        constexpr glm::vec3 kDimensions{ kSide, kSide, 300.0f };
        const auto dir = TempDir("forest-across-the-border");
        // A slope along the border, one grey a post, so both sides stand on the same ground.
        TArray<u8> pixels;
        TArray<f32> heights;
        for (u32 z = 0; z < 257u; ++z)
            for (u32 x = 0; x < 257u; ++x)
            {
                pixels.Add(static_cast<u8>(std::min(z, 255u)));
                heights.Add(static_cast<f32>(std::min(z, 255u)) / 255.0f);
            }
        ASSERT_NE(stbi_write_png((dir / "centre.png").string().c_str(), 257, 257, 1, pixels.GetData(), 257), 0);
        const auto path = dir / "local.terrain.json";
        // One opening on the border and one in the tile.
        std::ofstream(path) << R"({"Terrain":{"Heightmap":"centre.png","Forest":{"PatchMetres":340,"Seed":7,"CasterDistance":68,"Openings":[[1200,600,150],[1700,1000,60]]}}})";
        auto centre = TerrainData::LoadResident(path);
        ASSERT_TRUE(centre && centre->GetRecipe() && centre->GetRecipe()->Forest);
        // The same forest everywhere, so that a difference between the sides is the maps' own.
        ForestMask even = *centre->GetRecipe()->Forest;
        even.PatchMetres = 0.0f;
        ASSERT_TRUE(centre->SetForestMask(even));
        auto tile = Ref<TerrainTile>::Create();
        tile->WorldOrigin = { kSide, 0.0f, 0.0f };
        tile->SetTerrainData(TerrainData::FromCPUHeights(257u, std::move(heights)));
        // A trail that leaves the play area.
        const std::array cut{ ForestCorridor{ { 1100.0f, 1150.0f }, { 1300.0f, 1150.0f }, 30.0f } };
        ASSERT_TRUE(centre->SetForestClearings(cut));

        TArray<FoliageLayer> layers{ Species() };
        layers[0].Density = 0.02f;
        layers[0].BaseColor = { 0.3f, 0.6f, 0.4f };
        ForestPlacements trees;
        trees.SetNum(1);
        FoliagePlacement::GenerateLayer(layers[0], 0, centre->GetHeightData(), centre->GetResolution(),
                                        FoliagePlacement::SnapshotMasks(nullptr, centre.get()), kSide, kSide, kDimensions.z, trees[0]);
        const TArray<Ref<TerrainTile>> tiles{ tile };
        const ForestLand land(*centre, kDimensions, layers, trees, tiles);
        ASSERT_EQ(land.SquareOf(*tile), glm::ivec2(1, 0));
        const ForestImage inside = land.Bake({ 0, 0 });
        const ForestImage outside = land.Bake({ 1, 0 });
        ASSERT_EQ(inside.Size, ForestLand::MapSize({ 0, 0 }));
        ASSERT_EQ(outside.Size, ForestLand::MapSize({ 1, 0 }));

        struct Look
        {
            f64 Cover = 0.0;  // mean share of the ground
            f64 Green = 0.0;  // mean colour of the crowns
            f64 Detail = 0.0; // how much 1.2 m squares differ from each other
        };
        // A piece of a map, in metres from its corner.
        const auto look = [](const ForestImage& image, glm::vec2 low, glm::vec2 high)
        {
            constexpr u32 kSquares = 1024u;
            const u32 texels = image.Size / kSquares;
            const f32 square = kSide / kSquares;
            f64 cover = 0.0;
            f64 green = 0.0;
            f64 squared = 0.0;
            u64 count = 0;
            for (u32 z = static_cast<u32>(low.y / square); z < static_cast<u32>(high.y / square); ++z)
                for (u32 x = static_cast<u32>(low.x / square); x < static_cast<u32>(high.x / square); ++x)
                {
                    f64 here = 0.0;
                    for (u32 i = 0; i < std::max(texels, 1u) * std::max(texels, 1u); ++i)
                    {
                        // A map coarser than the squares answers with the texel around them.
                        const u32 u = texels > 0u ? x * texels + i % texels : x * image.Size / kSquares;
                        const u32 v = texels > 0u ? z * texels + i / texels : z * image.Size / kSquares;
                        const u8* pixel = image.Pixels.GetData() + (static_cast<sizet>(v) * image.Size + u) * 4u;
                        here += pixel[3] / 255.0;
                        green += pixel[1] / 255.0 / (std::max(texels, 1u) * std::max(texels, 1u));
                    }
                    here /= std::max(texels, 1u) * std::max(texels, 1u);
                    cover += here;
                    squared += here * here;
                    ++count;
                }
            const f64 n = static_cast<f64>(count);
            return Look{ cover / n, green / std::max(cover, 1e-6), std::sqrt(std::max(squared / n - cover * cover / (n * n), 0.0)) };
        };
        const Look in = look(inside, { 900.0f, 0.0f }, { 1200.0f, 400.0f });
        const Look out = look(outside, { 0.0f, 0.0f }, { 300.0f, 400.0f });
        ASSERT_GT(in.Cover, 0.3);
        EXPECT_NEAR(out.Cover / in.Cover, 1.0, 0.05);
        EXPECT_NEAR(out.Green / in.Green, 1.0, 0.05);
        EXPECT_NEAR(out.Detail / in.Detail, 1.0, 0.10);

        // No seam either: the crowns that stand on one side reach over to the other.
        const auto line = [&](const ForestImage& west, const ForestImage& east)
        {
            const Look before = look(west, { kSide - 2.4f, 0.0f }, { kSide, 400.0f });
            const Look after = look(east, { 0.0f, 0.0f }, { 2.4f, 400.0f });
            return 0.5 * (before.Cover + after.Cover) / (0.5 * (in.Cover + out.Cover));
        };
        EXPECT_NEAR(line(inside, outside), 1.0, 0.12);

        // The openings and the trail are where they were drawn, on both sides.
        EXPECT_LT(look(inside, { 1120.0f, 560.0f }, { 1200.0f, 640.0f }).Cover, 0.001);
        EXPECT_LT(look(outside, { 0.0f, 560.0f }, { 80.0f, 640.0f }).Cover, 0.001);
        EXPECT_LT(look(outside, { 480.0f, 980.0f }, { 520.0f, 1020.0f }).Cover, 0.001);
        EXPECT_LT(look(inside, { 1110.0f, 1140.0f }, { 1200.0f, 1160.0f }).Cover, 0.001);
        EXPECT_LT(look(outside, { 0.0f, 1140.0f }, { 90.0f, 1160.0f }).Cover, 0.001);

        // The controls: what was drawn before fails each of the three.
        const ForestImage habitat = ForestImage::FromHabitat(256u, *tile->GetTerrainData(), { kSide, 0.0f }, kDimensions, layers,
                                                             *centre->GetRecipe()->Forest, centre->GetForestClearings());
        const Look old = look(habitat, { 0.0f, 0.0f }, { 300.0f, 400.0f });
        EXPECT_GT(std::abs(old.Cover / in.Cover - 1.0), 0.05);
        EXPECT_LT(old.Detail / in.Detail, 0.3);
        const TArray<Ref<TerrainTile>> none;
        const ForestImage alone = ForestLand(*centre, kDimensions, layers, trees, none).Bake({ 0, 0 });
        EXPECT_LT(line(alone, outside), line(inside, outside) - 0.05);

        // Farther out the maps get coarser, never finer.
        for (i32 ring = 1; ring <= 4; ++ring)
            EXPECT_LE(ForestLand::MapSize({ ring, 0 }), ForestLand::MapSize({ 0, ring - 1 })) << ring;
        // The terrain shader measures a map against the play area's.
        std::ifstream in2(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders/include/TerrainLayerSampling.glsl");
        const std::string shader((std::istreambuf_iterator<char>(in2)), std::istreambuf_iterator<char>());
        EXPECT_NE(shader.find("OLO_FOREST_MAP_SIZE = " + std::to_string(ForestLand::MapSize({ 0, 0 })) + ".0;"), std::string::npos);
    }

    TEST(Forest, CanopyRejectsMaterialAndTexturePathsOutsideModelFolder)
    {
        const auto root = TempDir("canopy-path-containment");
        const auto modelDir = root / "model";
        const auto subMtlDir = modelDir / "materials";
        std::error_code ec;
        std::filesystem::create_directories(subMtlDir, ec);
        ASSERT_FALSE(ec);

        auto writeSolidPng = [](const std::filesystem::path& path, u8 r, u8 g, u8 b, u8 a)
        {
            std::array<u8, 4 * 4 * 4> px{};
            for (sizet i = 0; i < 16; ++i)
            {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = a;
            }
            ASSERT_NE(stbi_write_png(path.string().c_str(), 4, 4, 4, px.data(), 16), 0);
        };

        // Secret bright red image living OUTSIDE modelDir (in root).
        const auto outsidePng = root / "OutsideSecret.png";
        writeSolidPng(outsidePng, 240, 20, 20, 255);
        // Legitimate green image living INSIDE modelDir.
        writeSolidPng(modelDir / "InsideGreen.png", 20, 200, 30, 255);

        // Outside MTL referencing the outside PNG.
        std::ofstream(root / "Outside.mtl") << "newmtl Leaf\nmap_Kd OutsideSecret.png\n";
        // In-folder MTL attempting relative traversal to the outside PNG.
        std::ofstream(modelDir / "EscapeRel.mtl") << "newmtl Leaf\nmap_Kd ../OutsideSecret.png\n";
        // In-folder MTL attempting an absolute path to the outside PNG.
        std::ofstream(modelDir / "EscapeAbs.mtl") << "newmtl Leaf\nmap_Kd " << outsidePng.generic_string() << "\n";
        // Subfolder MTL validly referencing a texture relative to modelDir (matching Model::LoadMaterialTextures).
        std::ofstream(subMtlDir / "ValidSub.mtl") << "newmtl Leaf\nmap_Kd InsideGreen.png\n";

        auto writeObj = [&](const std::string& name, const std::string& mtllibRef)
        {
            const auto path = modelDir / name;
            std::ofstream(path) << "mtllib " << mtllibRef << "\nusemtl Leaf\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
            return path;
        };

        const auto escapeMtlObj = writeObj("EscapeMtl.obj", "../Outside.mtl");
        const auto escapeRelObj = writeObj("EscapeRel.obj", "EscapeRel.mtl");
        const auto escapeAbsObj = writeObj("EscapeAbs.obj", "EscapeAbs.mtl");
        const auto validSubObj = writeObj("ValidSub.obj", "materials/ValidSub.mtl");

        auto bakeCenterPixel = [&](const std::filesystem::path& meshPath) -> glm::ivec4
        {
            TArray<FoliageLayer> layers;
            auto layer = Species();
            layer.BaseColor = glm::vec3(0.2f, 0.35f, 0.9f); // Distinct blue BaseColor fallback
            layer.MeshPath = meshPath.string();
            layers.Add(layer);

            ForestPlacements trees;
            TArray<FoliagePlacement::Placement> single;
            FoliagePlacement::Placement p{};
            p.m_Row.PositionScale = glm::vec4(kExtent * 0.5f, 0.0f, kExtent * 0.5f, 2.0f);
            p.m_Row.RotationHeight = glm::vec4(0.0f, 24.0f, 0.0f, 0.0f);
            p.m_Row.ColorAlpha = glm::vec4(layer.BaseColor, 1.0f);
            single.Add(p);
            trees.Add(single);

            const auto img = ForestImage::FromTrees(32, glm::vec2(kExtent), layers, trees, {});
            EXPECT_EQ(img.Size, 32u);
            EXPECT_EQ(img.Pixels.Num(), 32 * 32 * 4);
            const i32 idx = static_cast<i32>((16u * 32u + 16u) * 4u);
            return glm::ivec4(img.Pixels[idx + 0], img.Pixels[idx + 1], img.Pixels[idx + 2], img.Pixels[idx + 3]);
        };

        // All three escape attempts must be rejected, preserving the blue BaseColor (B >> R).
        for (const auto& escaped : { escapeMtlObj, escapeRelObj, escapeAbsObj })
        {
            const glm::ivec4 px = bakeCenterPixel(escaped);
            EXPECT_GT(px.a, 200) << escaped.filename().string();
            EXPECT_GT(px.b, px.r + 80) << "escaping path must not load OutsideSecret.png: " << escaped.filename().string();
        }

        // Valid subfolder MTL referencing an image inside modelDir must succeed (green tint dominates red and blue).
        const glm::ivec4 validPx = bakeCenterPixel(validSubObj);
        EXPECT_GT(validPx.a, 200);
        EXPECT_GT(validPx.g, validPx.r + 40);
        EXPECT_GT(validPx.g, validPx.b + 10);
    }

    TEST(Forest, CanopyResolvesCardAlbedoMultipartFallbackAndSkipsInactiveLayers)
    {
        const auto dir = TempDir("canopy-card-multipart-inactive");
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
            const auto path = dir / name;
            EXPECT_NE(stbi_write_png(path.string().c_str(), 4, 4, 4, px.data(), 16), 0);
            return path;
        };

        const auto greenCardPng = writeSolidPng("CardGreen.png", 25, 195, 35, 255);
        const auto transparentCardPng = writeSolidPng("CardTransparent.png", 255, 255, 255, 127);
        const auto barkOpaquePng = writeSolidPng("BarkOpaque.png", 150, 95, 45, 255);
        const auto meshBluePng = writeSolidPng("MeshBlue.png", 30, 75, 215, 255);

        auto flatTile = Field(0.5f);
        const ForestMask uniformMask{ .Seed = 7, .PatchMetres = 0.0f };

        auto bakeSinglePlacement = [&](const FoliageLayer& layer) -> ForestImage
        {
            TArray<FoliageLayer> layers;
            layers.Add(layer);
            ForestPlacements trees;
            TArray<FoliagePlacement::Placement> single;
            FoliagePlacement::Placement p{};
            p.m_Row.PositionScale = glm::vec4(kExtent * 0.5f, 0.0f, kExtent * 0.5f, 2.0f);
            p.m_Row.RotationHeight = glm::vec4(0.0f, 24.0f, 0.0f, 0.0f);
            p.m_Row.ColorAlpha = glm::vec4(layer.BaseColor, 1.0f);
            single.Add(p);
            trees.Add(single);
            return ForestImage::FromTrees(32, glm::vec2(kExtent), layers, trees, {});
        };

        // 1. Card-only layer (empty MeshPath, valid AlbedoPath) uses AlbedoPath for color and cutoff discard.
        auto cardGreen = Species();
        cardGreen.BaseColor = glm::vec3(1.0f);
        cardGreen.MeshPath = {};
        cardGreen.AlbedoPath = greenCardPng.string();
        const auto cardGreenTrees = bakeSinglePlacement(cardGreen);
        ASSERT_EQ(cardGreenTrees.Size, 32u);
        ASSERT_EQ(cardGreenTrees.Pixels.Num(), 32 * 32 * 4);
        const i32 c32 = static_cast<i32>((16u * 32u + 16u) * 4u);
        EXPECT_GT(cardGreenTrees.Pixels[c32 + 3], 200u);
        EXPECT_GT(cardGreenTrees.Pixels[c32 + 1], cardGreenTrees.Pixels[c32 + 0] + 40u);
        EXPECT_GT(cardGreenTrees.Pixels[c32 + 1], cardGreenTrees.Pixels[c32 + 2] + 40u);

        auto cardTransparent = cardGreen;
        cardTransparent.AlphaCutoff = 0.5f;
        cardTransparent.AlbedoPath = transparentCardPng.string();
        const auto cardZeroTrees = bakeSinglePlacement(cardTransparent);
        ASSERT_EQ(cardZeroTrees.Size, 32u);
        ASSERT_EQ(cardZeroTrees.Pixels.Num(), 32 * 32 * 4);
        u32 cardZeroTreeAlpha = 0;
        for (i32 i = 3; i < cardZeroTrees.Pixels.Num(); i += 4)
            cardZeroTreeAlpha += cardZeroTrees.Pixels[i];
        EXPECT_EQ(cardZeroTreeAlpha, 0u);

        TArray<FoliageLayer> cardZeroLayers;
        cardZeroLayers.Add(cardTransparent);
        const auto cardZeroHabitat = ForestImage::FromHabitat(16, *flatTile, glm::vec2(0.0f),
                                                              glm::vec3(kExtent, kExtent, 1500.0f),
                                                              cardZeroLayers, uniformMask, {});
        ASSERT_EQ(cardZeroHabitat.Size, 16u);
        ASSERT_EQ(cardZeroHabitat.Pixels.Num(), 16 * 16 * 4);
        u32 cardZeroHabitatAlpha = 0;
        for (i32 i = 3; i < cardZeroHabitat.Pixels.Num(); i += 4)
            cardZeroHabitatAlpha += cardZeroHabitat.Pixels[i];
        EXPECT_EQ(cardZeroHabitatAlpha, 0u);

        // 2. Authored mesh keeps mesh-part albedo precedence over AlbedoPath.
        std::ofstream(dir / "Precedence.mtl") << "newmtl Leaf\nmap_Kd MeshBlue.png\n";
        const auto precedenceObj = dir / "Precedence.obj";
        std::ofstream(precedenceObj) << "mtllib Precedence.mtl\nusemtl Leaf\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        auto meshWithCard = Species();
        meshWithCard.BaseColor = glm::vec3(1.0f);
        meshWithCard.MeshPath = precedenceObj.string();
        meshWithCard.AlbedoPath = greenCardPng.string();
        const auto precedenceImg = bakeSinglePlacement(meshWithCard);
        ASSERT_EQ(precedenceImg.Size, 32u);
        EXPECT_GT(precedenceImg.Pixels[c32 + 3], 200u);
        EXPECT_GT(precedenceImg.Pixels[c32 + 2], precedenceImg.Pixels[c32 + 1] + 40u);

        // 2b. Impostor-only layer (UseAuthoredMesh=false, UseImpostor=true) also resolves
        // MeshPath's material albedo rather than falling back to the card albedo.
        auto impostorOnly = Species();
        impostorOnly.BaseColor = glm::vec3(1.0f);
        impostorOnly.UseAuthoredMesh = false;
        impostorOnly.UseImpostor = true;
        impostorOnly.MeshPath = precedenceObj.string();
        impostorOnly.AlbedoPath = greenCardPng.string();
        const auto impostorOnlyImg = bakeSinglePlacement(impostorOnly);
        ASSERT_EQ(impostorOnlyImg.Size, 32u);
        EXPECT_GT(impostorOnlyImg.Pixels[c32 + 3], 200u);
        EXPECT_GT(impostorOnlyImg.Pixels[c32 + 2], impostorOnlyImg.Pixels[c32 + 1] + 40u);

        // 2c. Shared bark classifier covers both material names and texture filenames.
        EXPECT_TRUE(ForestCanopy::IsBarkMaterial("Bark", "wood.png"));
        EXPECT_TRUE(ForestCanopy::IsBarkMaterial("ConiferTrunkMat", "surface.png"));
        EXPECT_TRUE(ForestCanopy::IsBarkMaterial("TreeMat", "spruce_bark.png"));
        EXPECT_FALSE(ForestCanopy::IsBarkMaterial("Foliage", "spruce_needles.png"));

        // 3. Multipart OBJ where the preferred foliage map fails AlphaCutoff falls back to
        // another visible used material (BarkOpaque.png) instead of hiding the entire species.
        std::ofstream(dir / "Multipart.mtl")
            << "newmtl Foliage\nmap_Kd CardTransparent.png\n"
            << "newmtl Bark\nmap_Kd BarkOpaque.png\n";
        const auto multipartObj = dir / "Multipart.obj";
        std::ofstream(multipartObj)
            << "mtllib Multipart.mtl\nusemtl Foliage\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"
            << "usemtl Bark\nv 0 1 0\nv 1 1 0\nv 0 2 0\nf 4 5 6\n";
        auto multipartLayer = Species();
        multipartLayer.BaseColor = glm::vec3(1.0f);
        multipartLayer.AlphaCutoff = 0.5f;
        multipartLayer.MeshPath = multipartObj.string();
        const auto multipartImg = bakeSinglePlacement(multipartLayer);
        ASSERT_EQ(multipartImg.Size, 32u);
        EXPECT_GT(multipartImg.Pixels[c32 + 3], 200u);
        EXPECT_GT(multipartImg.Pixels[c32 + 0], multipartImg.Pixels[c32 + 2] + 30u);

        // 4. Disabled and zero-density layers contribute zero coverage without opening their assets.
        auto disabledLayer = cardGreen;
        disabledLayer.Enabled = false;
        const auto disabledImg = bakeSinglePlacement(disabledLayer);
        ASSERT_EQ(disabledImg.Size, 32u);
        ASSERT_EQ(disabledImg.Pixels.Num(), 32 * 32 * 4);
        u32 disabledAlpha = 0;
        for (i32 i = 3; i < disabledImg.Pixels.Num(); i += 4)
            disabledAlpha += disabledImg.Pixels[i];
        EXPECT_EQ(disabledAlpha, 0u);

        auto zeroDensityLayer = cardGreen;
        zeroDensityLayer.Density = 0.0f;
        const auto zeroDensityImg = bakeSinglePlacement(zeroDensityLayer);
        ASSERT_EQ(zeroDensityImg.Size, 32u);
        ASSERT_EQ(zeroDensityImg.Pixels.Num(), 32 * 32 * 4);
        u32 zeroDensityAlpha = 0;
        for (i32 i = 3; i < zeroDensityImg.Pixels.Num(); i += 4)
            zeroDensityAlpha += zeroDensityImg.Pixels[i];
        EXPECT_EQ(zeroDensityAlpha, 0u);
    }

    // A grey or grey-alpha card PNG uploads as linear R8 / RG8 with no swizzle, so the
    // card samples (r, 0, 0, 1) and (r, g, 0, 1). The canopy mean must match that rather
    // than an sRGB grey with an alpha test.
    TEST(Forest, CanopyCardMeanSamplesGreyAndGreyAlphaPngsAsTheCardDraws)
    {
        const auto dir = TempDir("canopy-card-r8-rg8");
        std::array<u8, 4 * 4> grey{};
        grey.fill(128u);
        const auto greyPng = dir / "Grey.png";
        ASSERT_NE(stbi_write_png(greyPng.string().c_str(), 4, 4, 1, grey.data(), 4), 0);
        std::array<u8, 4 * 4 * 2> greyAlpha{};
        for (sizet i = 0; i < 16; ++i)
        {
            greyAlpha[i * 2 + 0] = 128u;
            greyAlpha[i * 2 + 1] = 64u;
        }
        const auto greyAlphaPng = dir / "GreyAlpha.png";
        ASSERT_NE(stbi_write_png(greyAlphaPng.string().c_str(), 4, 4, 2, greyAlpha.data(), 8), 0);

        auto layer = Species();
        layer.MeshPath = {};
        layer.AlphaCutoff = 0.5f;
        constexpr f32 kTolerance = 1.0e-4f;

        layer.AlbedoPath = greyPng.string();
        const glm::vec4 r8 = ForestCanopy::ResolveCardAlbedoMean(layer);
        EXPECT_NEAR(r8.r, 128.0f / 255.0f, kTolerance) << "R8 is linear: no sRGB decode";
        EXPECT_NEAR(r8.g, 0.0f, kTolerance) << "R8 samples (r, 0, 0, 1)";
        EXPECT_NEAR(r8.b, 0.0f, kTolerance);
        EXPECT_NEAR(r8.a, 1.0f, kTolerance);

        layer.AlbedoPath = greyAlphaPng.string();
        const glm::vec4 rg8 = ForestCanopy::ResolveCardAlbedoMean(layer);
        EXPECT_NEAR(rg8.r, 128.0f / 255.0f, kTolerance);
        EXPECT_NEAR(rg8.g, 64.0f / 255.0f, kTolerance) << "RG8 samples its second channel as green, not alpha";
        EXPECT_NEAR(rg8.b, 0.0f, kTolerance);
        EXPECT_NEAR(rg8.a, 1.0f, kTolerance) << "RG8 samples alpha 1, so the cutoff discards nothing";
    }

    TEST(Forest, TheCanopyTakesOverWhatTheTreesLeave)
    {
        // The three species of the start mountain as they are authored, and with an earlier curve and a
        // least height on the screen.
        const auto species = [](f32 density, f32 low, f32 high)
        {
            FoliageLayer layer;
            layer.Density = density;
            layer.MinHeight = low;
            layer.MaxHeight = high;
            layer.MinScale = layer.MaxScale = 1.0f;
            layer.ViewDistance = 1400.0f;
            layer.FadeStartDistance = 900.0f;
            layer.UseDensityLod = true;
            layer.DensityLodStartDistance = 550.0f;
            layer.DensityLodEndDistance = 1350.0f;
            layer.DensityLodMinFraction = 0.35f;
            layer.DensityLodMaxScale = 1.25f;
            return layer;
        };
        const TArray<FoliageLayer> authored{ species(0.009f, 11.0f, 24.0f), species(0.003f, 10.0f, 22.0f), species(0.003f, 8.0f, 18.0f) };
        auto earlier = authored;
        for (auto& layer : earlier)
        {
            layer.DensityLodStartDistance = 300.0f;
            layer.DensityLodEndDistance = 1000.0f;
            layer.DensityLodMinFraction = 0.3f;
            layer.DensityLodMaxScale = 1.35f;
            layer.FadeStartDistance = 800.0f;
            layer.ViewDistance = 1300.0f;
            layer.MinScreenHeight = 14.0f;
        }
        auto plain = authored;
        for (auto& layer : plain)
            layer.UseDensityLod = false;
        // The start valley's spruces: they shrink away instead of dissolving.
        auto solid = authored;
        for (auto& layer : solid)
        {
            layer.LodSolidFade = true;
            layer.DensityLodEndDistance = 2600.0f;
            layer.DensityLodMinFraction = 0.30f;
            layer.FadeStartDistance = 2200.0f;
            layer.ViewDistance = 3000.0f;
        }

        constexpr f32 kPixelScale = 1303.7f;
        for (const TArray<FoliageLayer>* layers : std::array<const TArray<FoliageLayer>*, 4>{ &authored, &earlier, &plain, &solid })
        {
            const glm::vec2 ends = ForestCanopy::FitHandover(*layers, kPixelScale);
            ASSERT_LT(ends.x, ends.y);
            EXPECT_FLOAT_EQ(ForestCanopy::DrawnCover(*layers, kPixelScale, 50.0f), 1.0f);
            const f32 gone = (*layers)[0].ViewDistance + 100.0f;
            EXPECT_FLOAT_EQ(ForestCanopy::DrawnCover(*layers, kPixelScale, gone), 0.0f);
            for (f32 dist = 0.0f; dist < gone; dist += 7.0f)
            {
                // As oloTerrainApplyMacroMap adds the colour to the trees it assumes, in a forest that covers half the ground.
                constexpr f32 kForest = 0.5f;
                const f32 assumed = ForestCanopy::TreesLeft(ends, dist);
                const f32 colour = (1.0f - assumed) / (1.0f - assumed * kForest);
                const f32 drawn = ForestCanopy::DrawnCover(*layers, kPixelScale, dist);
                const f32 cover = 1.0f - (1.0f - drawn * kForest) * (1.0f - colour * kForest);
                EXPECT_NEAR(cover / kForest, 1.0f, 0.09f) << "the forest is thinner or thicker at " << dist << " m";
            }
        }
        const glm::vec2 today = ForestCanopy::FitHandover(authored, kPixelScale);
        EXPECT_LT(ForestCanopy::FitHandover(earlier, kPixelScale).x, today.x);
        // Half the lines on the screen: trees stop sooner, and the canopy is there sooner.
        EXPECT_LT(ForestCanopy::FitHandover(earlier, 0.5f * kPixelScale).y, ForestCanopy::FitHandover(earlier, kPixelScale).y);
        // Nothing to hand over from.
        EXPECT_GT(ForestCanopy::FitHandover({}, kPixelScale).y, 0.0f);
    }

    TEST(Forest, TheCanopyIsTheColourOfThePlantsSurfaceAndNotOfItsAtlas)
    {
        // An atlas with bark on its left half and needles on its right, cut out of the lower part.
        constexpr u32 kAtlas = 64;
        TArray<u8> pixels;
        for (u32 y = 0; y < kAtlas; ++y)
            for (u32 x = 0; x < kAtlas; ++x)
            {
                const bool bark = x < kAtlas / 2u;
                pixels.Add(bark ? 180 : 20);
                pixels.Add(bark ? 60 : 160);
                pixels.Add(20);
                pixels.Add(y < kAtlas / 4u && !bark ? 0 : 255);
            }
        // Nineteen twentieths of the tree is needles.
        TArray<glm::vec2> surface;
        for (u32 i = 0; i < 2000; ++i)
        {
            const f32 along = static_cast<f32>(i % 97) / 97.0f;
            const f32 up = static_cast<f32>(i % 89) / 89.0f;
            surface.Add(i % 20u == 0u ? glm::vec2(0.5f * along, up) : glm::vec2(0.5f + 0.5f * along, up));
        }
        const std::span<const glm::vec2> samples(surface.GetData(), static_cast<sizet>(surface.Num()));
        const auto atlas = ForestCanopy::ComputeTextureMeanFromRgba(pixels.GetData(), kAtlas * kAtlas, 0.5f);
        const auto plant = ForestCanopy::ComputeSurfaceMeanFromRgba(pixels.GetData(), kAtlas, kAtlas, 0.5f, samples);
        TArray<glm::vec2> needles{ { 0.75f, 0.9f } };
        const auto green = ForestCanopy::ComputeSurfaceMeanFromRgba(pixels.GetData(), kAtlas, kAtlas, 0.5f, { needles.GetData(), 1 });
        EXPECT_GT(atlas.r, atlas.g) << "the atlas alone makes a brown forest";
        EXPECT_GT(plant.g, 4.0f * plant.r);
        EXPECT_NEAR(plant.g, green.g, 0.1f * green.g);
        // Tiled UVs repeat, and a surface that is all cut away falls back to the texture.
        TArray<glm::vec2> tiled{ { 7.75f, -3.1f } };
        const auto repeated = ForestCanopy::ComputeSurfaceMeanFromRgba(pixels.GetData(), kAtlas, kAtlas, 0.5f, { tiled.GetData(), 1 });
        EXPECT_TRUE(Math::BitwiseEqual(repeated, green));
        TArray<glm::vec2> cutAway{ { 0.75f, 0.1f } };
        const auto fallback = ForestCanopy::ComputeSurfaceMeanFromRgba(pixels.GetData(), kAtlas, kAtlas, 0.5f, { cutAway.GetData(), 1 });
        EXPECT_TRUE(Math::BitwiseEqual(fallback, atlas));
    }
    TEST(Forest, InteriorClearingChangeReachesNoHorizonTileWhenOldRoadCrossesEdge)
    {
        const glm::vec3 dims(10000.0f, 10000.0f, 1200.0f);
        const f32 crownReach = 25.0f;
        const ForestCorridor oldRoad{ { -400.0f, 5000.0f }, { 1500.0f, 5000.0f }, 30.0f };
        const ForestCorridor interior{ { 3000.0f, 3000.0f }, { 4800.0f, 4200.0f }, 40.0f };
        const ForestCorridor eastEdge{ { 9800.0f, 4000.0f }, { 10300.0f, 4200.0f }, 30.0f };

        const TArray<ForestCorridor> base{ oldRoad };
        const TArray<ForestCorridor> withInterior{ oldRoad, interior };
        const TArray<ForestCorridor> withEast{ oldRoad, interior, eastEdge };

        const auto diffInterior = ForestCanopy::ChangedClearings(
            { base.GetData(), static_cast<sizet>(base.Num()) },
            { withInterior.GetData(), static_cast<sizet>(withInterior.Num()) });
        EXPECT_FALSE(ForestCanopy::ClearingReachesHorizon({ diffInterior.GetData(), static_cast<sizet>(diffInterior.Num()) }, dims));
        for (i32 sz = -3; sz <= 3; ++sz)
            for (i32 sx = -3; sx <= 3; ++sx)
                if (sx != 0 || sz != 0)
                    EXPECT_FALSE(ForestCanopy::ClearingReachesTile(
                        { diffInterior.GetData(), static_cast<sizet>(diffInterior.Num()) }, { sx, sz }, dims, crownReach));

        const auto diffEast = ForestCanopy::ChangedClearings(
            { withInterior.GetData(), static_cast<sizet>(withInterior.Num()) },
            { withEast.GetData(), static_cast<sizet>(withEast.Num()) });
        EXPECT_TRUE(ForestCanopy::ClearingReachesHorizon({ diffEast.GetData(), static_cast<sizet>(diffEast.Num()) }, dims));
        u32 reached = 0;
        for (i32 sz = -3; sz <= 3; ++sz)
            for (i32 sx = -3; sx <= 3; ++sx)
                if ((sx != 0 || sz != 0) &&
                    ForestCanopy::ClearingReachesTile(
                        { diffEast.GetData(), static_cast<sizet>(diffEast.Num()) }, { sx, sz }, dims, crownReach))
                {
                    ++reached;
                    EXPECT_EQ(glm::ivec2(sx, sz), glm::ivec2(1, 0));
                }
        EXPECT_EQ(reached, 1u);
    }
} // namespace OloEngine::Tests
