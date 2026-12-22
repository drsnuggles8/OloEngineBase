// OLO_TEST_LAYER: unit

// The drawn form of a terrain (issue #2173): the relief and the shares that change
// how ground looks and never where it is, and the adaptive mesh of the mountains
// around the playable square. Runs on the slice valley's own files, without a GPU.

#include "OloEnginePCH.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainForm.h"
#include "OloEngine/Terrain/TerrainHorizonMesh.h"
#include "OloEngine/Terrain/TerrainSurfaceShading.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <map>
#include <sstream>
#include <vector>

using namespace OloEngine;
namespace fs = std::filesystem;

namespace
{
    constexpr f32 kExtent = 10000.0f;
    constexpr f32 kHeightScale = 1500.0f;

    fs::path Recipe()
    {
        return fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json";
    }

    Ref<TerrainData> Valley()
    {
        auto data = TerrainData::LoadResident(Recipe());
        EXPECT_TRUE(data && data->GetRecipe() && data->GetRecipe()->Form);
        return data;
    }

    Ref<TerrainTile> Mountain(const TerrainData& centre, i32 x, i32 z)
    {
        auto tile = Ref<TerrainTile>::Create();
        tile->GridX = x;
        tile->GridZ = z;
        tile->WorldSizeX = tile->WorldSizeZ = kExtent;
        tile->HeightScale = kHeightScale;
        const auto file = centre.GetRecipe()->HorizonDirectory / TerrainRecipe::TileName(x, z);
        EXPECT_TRUE(tile->LoadHorizon(file.string(), centre.GetRecipe()->TileResolution)) << file;
        (void)tile->MatchCentreBorder(centre);
        return tile;
    }

    TerrainHorizonMesh MeshOf(const TerrainTile& tile)
    {
        const glm::ivec2 at(tile.GridX, tile.GridZ);
        return TerrainHorizonMesh::Build(*tile.GetTerrainData(), glm::vec2(kExtent), kHeightScale, at, tile.CentreEdgeMetres(),
                                         TerrainHorizonMesh::AllowedErrorMetres(at, kExtent));
    }

    // The mesh's height along one of its edges, as straight lines between its vertices.
    std::map<f32, f32> EdgeProfile(const TerrainHorizonMesh& mesh, bool alongZ, f32 fixed)
    {
        std::map<f32, f32> profile;
        for (const auto& vertex : mesh.Vertices)
        {
            const f32 across = alongZ ? vertex.Position.x : vertex.Position.z;
            if (std::abs(across - fixed) < 0.01f)
                profile[alongZ ? vertex.Position.z : vertex.Position.x] = vertex.Position.y;
        }
        return profile;
    }

    f32 At(const std::map<f32, f32>& profile, f32 along)
    {
        auto high = profile.lower_bound(along);
        if (high == profile.end())
            return std::prev(high)->second;
        if (high == profile.begin())
            return high->second;
        const auto low = std::prev(high);
        return glm::mix(low->second, high->second, (along - low->first) / (high->first - low->first));
    }
} // namespace

TEST(TerrainForm, LoadingItMovesNoHeight)
{
    auto data = Valley();
    const std::vector<f32> before(data->GetHeightData().begin(), data->GetHeightData().end());
    const u64 revision = data->GetHeightRevision();
    ASSERT_TRUE(data->LoadForm(kHeightScale));
    EXPECT_EQ(data->GetHeightRevision(), revision);
    EXPECT_TRUE(std::ranges::equal(before, data->GetHeightData(), [](f32 a, f32 b)
                                   { return Math::BitwiseEqual(a, b); }));
}

TEST(TerrainForm, GradedGroundLosesItsReliefAndAnUndoBringsItBack)
{
    auto data = Valley();
    const auto form = data->LoadForm(kHeightScale);
    ASSERT_TRUE(form);
    // The steepest relief of the middle of the map, so that there is something to lose.
    glm::vec2 at(0.5f);
    for (f32 z = 0.3f; z < 0.7f; z += 0.002f)
    {
        for (f32 x = 0.3f; x < 0.7f; x += 0.002f)
        {
            if (glm::length(form->ReliefAt(x, z)) > glm::length(form->ReliefAt(at.x, at.y)))
                at = { x, z };
        }
    }
    const glm::vec2 surveyed = form->ReliefAt(at.x, at.y);
    ASSERT_GT(glm::length(surveyed), 0.3f);
    const glm::vec2 elsewhere(at.x + 0.05f, at.y);
    const glm::vec2 untouched = form->ReliefAt(elsewhere.x, elsewhere.y);

    const u32 n = data->GetResolution();
    const u32 x0 = static_cast<u32>(at.x * static_cast<f32>(n - 1)) - 4;
    const u32 z0 = static_cast<u32>(at.y * static_cast<f32>(n - 1)) - 4;
    constexpr u32 size = 10;
    std::vector<f32> original;
    for (u32 z = 0; z < size; ++z)
        for (u32 x = 0; x < size; ++x)
            original.push_back(data->GetHeightData()[static_cast<i32>((z0 + z) * n + x0 + x)]);
    std::vector<f32> graded(original);
    for (f32& h : graded)
        h += 2.0f / kHeightScale;

    ASSERT_TRUE(data->ReplaceRegion(x0, z0, size, size, graded));
    data->FollowFormEdit({ x0, z0, x0 + size, z0 + size }, kHeightScale);
    EXPECT_LT(glm::length(form->ReliefAt(at.x, at.y)), 1e-4f);
    EXPECT_LT(glm::length(form->SharesAt(at.x, at.y)), 1e-4f);
    EXPECT_TRUE(Math::BitwiseEqual(form->ReliefAt(elsewhere.x, elsewhere.y), untouched));

    ASSERT_TRUE(data->ReplaceRegion(x0, z0, size, size, original));
    data->FollowFormEdit({ x0, z0, x0 + size, z0 + size }, kHeightScale);
    EXPECT_NEAR(glm::length(form->ReliefAt(at.x, at.y) - surveyed), 0.0f, 1e-5f);
}

TEST(TerrainForm, AFieldAlreadyGradedLoadsWithoutTheReliefThere)
{
    auto data = Valley();
    const u32 n = data->GetResolution();
    const std::vector<f32> flat(32 * 32, 0.5f);
    ASSERT_TRUE(data->ReplaceRegion(n / 2, n / 2, 32, 32, flat));
    const auto form = data->LoadForm(kHeightScale);
    ASSERT_TRUE(form);
    const f32 middle = (static_cast<f32>(n / 2) + 16.0f) / static_cast<f32>(n - 1);
    EXPECT_LT(glm::length(form->ReliefAt(middle, middle)), 1e-4f);
}

TEST(TerrainForm, SharesGoToTheNamedLayersAndTheRestKeepTheirProportions)
{
    std::array<f32, MAX_TERRAIN_LAYERS> weights{ 0.6f, 0.2f, 0.0f, 0.2f };
    TerrainForm::Apply({ 0.5f, 0.2f }, { 1, 2 }, weights);
    EXPECT_NEAR(weights[1], 0.5f, 1e-6f);
    EXPECT_NEAR(weights[2], 0.2f, 1e-6f);
    EXPECT_NEAR(weights[0] / weights[3], 3.0f, 1e-4f);
    EXPECT_NEAR(weights[0] + weights[1] + weights[2] + weights[3], 1.0f, 1e-6f);

    // The rules called it all rock; the survey knows it is a wooded slope.
    std::array<f32, MAX_TERRAIN_LAYERS> steep{ 0.0f, 1.0f };
    TerrainForm::Apply({ 0.0f, 0.0f }, { 1, -1 }, steep);
    EXPECT_NEAR(steep[0], 1.0f, 1e-6f);
    EXPECT_NEAR(steep[1], 0.0f, 1e-6f);

    std::array<f32, MAX_TERRAIN_LAYERS> unnamed{ 0.3f, 0.7f };
    TerrainForm::Apply({ 1.0f, 0.0f }, {}, unnamed);
    EXPECT_NEAR(unnamed[1], 0.7f, 1e-6f);
}

TEST(TerrainForm, TheReliefNormalIsTheSurveyedSlope)
{
    const glm::vec2 ground(0.4f, -0.1f);
    const glm::vec2 surveyed(0.9f, 0.3f);
    const glm::vec3 normal = glm::normalize(glm::vec3(-ground.x, 1.0f, -ground.y));
    const glm::vec3 full = TerrainSurfaceShading::ReliefNormal(normal, surveyed - ground, 1.0f);
    EXPECT_NEAR(-full.x / full.y, surveyed.x, 1e-5f);
    EXPECT_NEAR(-full.z / full.y, surveyed.y, 1e-5f);
    const glm::vec3 none = TerrainSurfaceShading::ReliefNormal(normal, surveyed - ground, 0.0f);
    EXPECT_NEAR(glm::distance(none, normal), 0.0f, 1e-6f);
    EXPECT_FLOAT_EQ(TerrainSurfaceShading::ReliefShare(40.0f, 60.0f, 320.0f), 0.0f);
    EXPECT_FLOAT_EQ(TerrainSurfaceShading::ReliefShare(400.0f, 60.0f, 320.0f), 1.0f);
}

TEST(TerrainForm, TheReliefFadesOutTowardsTheHorizon)
{
    const auto form = Valley()->LoadForm(kHeightScale);
    ASSERT_TRUE(form);
    // The mountains beyond are lit by their own heights: at the border both sides
    // must be, or it shows as a line.
    for (f32 along = 0.0f; along <= 1.0f; along += 0.01f)
    {
        EXPECT_LT(glm::length(form->ReliefAt(along, 0.0f)), 0.01f);
        EXPECT_LT(glm::length(form->ReliefAt(1.0f, along)), 0.01f);
    }
}

TEST(TerrainForm, ARecipeRefusesUnsafeOrBackwardsForms)
{
    const auto parse = [](const std::string& form)
    {
        std::istringstream text(R"({"Terrain":{"Heightmap":"a.png","Form":)" + form + "}}");
        return TerrainRecipe::Parse(text, "folder").has_value();
    };
    EXPECT_TRUE(parse(R"({"Relief":"r.png","Shares":"s.png"})"));
    EXPECT_FALSE(parse(R"({"Relief":"../r.png","Shares":"s.png"})"));
    EXPECT_FALSE(parse(R"({"Relief":"r.png","Shares":"C:s.png"})"));
    EXPECT_FALSE(parse(R"({"Relief":"r.png"})"));
    EXPECT_FALSE(parse(R"({"Relief":"r.png","Shares":"s.png","NearMetres":300,"FarMetres":200})"));
}

TEST(TerrainHorizonMesh, EveryTileIsOneClosedSheetWithinTodaysTriangles)
{
    const auto centre = Valley();
    const i32 radius = centre->GetRecipe()->Radius;
    sizet triangles = 0;
    for (i32 z = -radius; z <= radius; ++z)
    {
        for (i32 x = -radius; x <= radius; ++x)
        {
            if (x == 0 && z == 0)
                continue;
            const auto mesh = MeshOf(*Mountain(*centre, x, z));
            ASSERT_GT(mesh.Indices.Num(), 0) << x << ", " << z;
            ASSERT_EQ(mesh.Indices.Num() % 3, 0);
            triangles += static_cast<sizet>(mesh.Indices.Num()) / 3;

            // Seen from above every triangle winds the same way, and together they
            // cover the tile exactly once.
            f64 area = 0.0;
            std::map<std::pair<u32, u32>, i32> edges;
            for (i32 i = 0; i < mesh.Indices.Num(); i += 3)
            {
                const std::array<u32, 3> t{ mesh.Indices[i], mesh.Indices[i + 1], mesh.Indices[i + 2] };
                const glm::dvec3 a(mesh.Vertices[static_cast<i32>(t[0])].Position);
                const glm::dvec3 b(mesh.Vertices[static_cast<i32>(t[1])].Position);
                const glm::dvec3 c(mesh.Vertices[static_cast<i32>(t[2])].Position);
                const f64 twice = (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
                ASSERT_LT(twice, 0.0) << "triangle " << i / 3 << " of " << x << ", " << z;
                area -= 0.5 * twice;
                for (u32 side = 0; side < 3; ++side)
                    ++edges[std::minmax(t[side], t[(side + 1) % 3])];
            }
            EXPECT_NEAR(area, static_cast<f64>(kExtent) * kExtent, 1.0);
            for (const auto& [edge, uses] : edges)
            {
                if (uses == 2)
                    continue;
                ASSERT_EQ(uses, 1);
                const glm::vec2 a = mesh.Vertices[static_cast<i32>(edge.first)].TexCoord;
                const glm::vec2 b = mesh.Vertices[static_cast<i32>(edge.second)].TexCoord;
                const auto onSide = [](f32 p, f32 q)
                { return (p < 1e-6f && q < 1e-6f) || (p > 1.0f - 1e-6f && q > 1.0f - 1e-6f); };
                ASSERT_TRUE(onSide(a.x, b.x) || onSide(a.y, b.y)) << "a hole inside tile " << x << ", " << z;
            }

            u32 previous = static_cast<u32>(mesh.Indices.Num());
            u32 total = 0;
            for (const u32 count : mesh.ShadowIndexCounts)
            {
                EXPECT_LE(count, previous);
                previous = count;
                total += count;
            }
            EXPECT_EQ(total, static_cast<u32>(mesh.ShadowIndices.Num()));
        }
    }
    // 48 tiles of 64 x 64 quads is what the horizon cost before.
    EXPECT_LE(triangles, 48u * 64u * 64u * 2u);
}

TEST(TerrainHorizonMesh, NeighboursDrawTheSameLineAlongTheirSharedEdge)
{
    const auto centre = Valley();
    for (const auto& [x, z] : { std::pair{ 1, 1 }, std::pair{ -2, 0 }, std::pair{ 0, 2 }, std::pair{ -3, -3 } })
    {
        const auto here = MeshOf(*Mountain(*centre, x, z));
        const auto east = MeshOf(*Mountain(*centre, x + 1, z));
        const auto a = EdgeProfile(here, true, kExtent);
        const auto b = EdgeProfile(east, true, 0.0f);
        ASSERT_GE(a.size(), 65u);
        for (f32 along = 0.0f; along <= kExtent; along += 13.0f)
            ASSERT_NEAR(At(a, along), At(b, along), 0.1f) << x << ", " << z << " at " << along << " m";
    }
}

TEST(TerrainHorizonMesh, TheRimCarriesEveryPostOfThePlayableSquare)
{
    auto centre = Valley();
    const u32 n = centre->GetResolution();
    // A grade between two of the horizon's own posts.
    const std::array<f32, 1> grade{ 0.9f };
    ASSERT_TRUE(centre->ReplaceRegion(n - 1, 10, 1, 1, grade));
    for (const auto& [x, z] : { std::pair{ -1, 0 }, std::pair{ 1, 0 }, std::pair{ 0, -1 }, std::pair{ 0, 1 } })
    {
        const auto profile = EdgeProfile(MeshOf(*Mountain(*centre, x, z)), x != 0, (x + z) < 0 ? kExtent : 0.0f);
        ASSERT_EQ(profile.size(), n);
        u32 post = 0;
        for (const auto& [along, height] : profile)
        {
            const u32 col = x == 0 ? post : (x > 0 ? n - 1 : 0);
            const u32 row = z == 0 ? post : (z > 0 ? n - 1 : 0);
            EXPECT_NEAR(height, centre->GetHeightData()[static_cast<i32>(row * n + col)] * kHeightScale, 0.05f);
            ++post;
        }
    }
}

TEST(TerrainHorizonMesh, ASummitKeepsItsHeight)
{
    // A grid of 156 m quads cut the summits of the first ring by up to 50 m.
    const auto centre = Valley();
    for (const auto& [x, z] : { std::pair{ 0, 1 }, std::pair{ -1, -1 }, std::pair{ 1, 2 } })
    {
        const auto tile = Mountain(*centre, x, z);
        const auto mesh = MeshOf(*tile);
        const auto& heights = tile->GetTerrainData()->GetHeightData();
        const f32 summit = *std::ranges::max_element(heights) * kHeightScale;
        f32 drawn = 0.0f;
        for (const auto& vertex : mesh.Vertices)
            drawn = std::max(drawn, vertex.Position.y);
        EXPECT_NEAR(drawn, summit, TerrainHorizonMesh::AllowedErrorMetres({ x, z }, kExtent)) << x << ", " << z;
    }
}

TEST(TerrainHorizonMesh, NoStepLiesJustOutsideThePlayableSquare)
{
    // The two sides come from different surveys, one of them with the forest on it.
    // Ground just outside may be no steeper than ground just inside can be.
    const auto centre = Valley();
    const u32 n = centre->GetResolution();
    const auto inside = [&](u32 row, u32 col)
    { return centre->GetHeightData()[static_cast<i32>(row * n + col)] * kHeightScale; };
    const auto east = Mountain(*centre, 1, 0);
    const auto& outside = east->GetTerrainData()->GetHeightData();
    const u32 m = east->GetTerrainData()->GetResolution();
    const u32 ratio = (n - 1) / (m - 1);
    f32 steepestInside = 0.0f;
    f32 steepestOutside = 0.0f;
    for (u32 post = 0; post < m; ++post)
    {
        const f32 rim = inside(post * ratio, n - 1);
        steepestInside = std::max(steepestInside, std::abs(rim - inside(post * ratio, n - 1 - ratio)));
        steepestOutside = std::max(steepestOutside, std::abs(outside[static_cast<i32>(post * m + 1)] * kHeightScale - rim));
    }
    EXPECT_LT(steepestOutside, 1.5f * steepestInside);
}
