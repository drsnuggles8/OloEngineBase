// OLO_TEST_LAYER: L1
// The published snow map (issue #2165): its encoding, its reads, the run
// rasteriser, the baked reliefs, and the numbers its shaders repeat.
#include "OloEnginePCH.h"
#include "TestPaths.h"

#include "TestPaths.h"

#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Snow/SnowRelief.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <regex>
#include <sstream>
#include <string>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

namespace
{
    using Map = SnowSurfaceMap;

    // 10 km across in 160 cells, like the first user of the map.
    Ref<Map> Mountain()
    {
        auto map = Ref<Map>::Create();
        EXPECT_TRUE(map->Configure(160, 160, { -5000.0f, -5000.0f }, { 10000.0f, 0.0f }, { 0.0f, 10000.0f }));
        return map;
    }

    glm::vec2 CellCentre(i32 x, i32 z)
    {
        return glm::vec2(-5000.0f) + (glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) + 0.5f) * 62.5f;
    }

    std::string ShaderSource(const char* name)
    {
        std::ifstream file(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders/include" / name);
        EXPECT_TRUE(file) << name;
        std::stringstream text;
        text << file.rdbuf();
        return text.str();
    }

    f32 ShaderConstant(const std::string& source, const std::string& name)
    {
        std::smatch match;
        const bool found = std::regex_search(source, match, std::regex("const float " + name + R"(\s*=\s*([0-9.]+))"));
        EXPECT_TRUE(found) << name;
        return found ? std::stof(match[1].str()) : std::numeric_limits<f32>::quiet_NaN();
    }
} // namespace

TEST(SnowSurfaceMap, ThinSnowKeepsMillimetresAndNeverReadsAsBare)
{
    EXPECT_EQ(Map::Encode({}).Depth, 0);
    EXPECT_GT(Map::Encode({ .DepthMetres = 1e-6f }).Depth, 0);
    for (const f32 depth : { 0.01f, 0.05f, 0.10f, 0.30f })
        EXPECT_NEAR(Map::Decode(Map::Encode({ .DepthMetres = depth })).DepthMetres, depth, 0.0035f) << depth;
    EXPECT_NEAR(Map::Decode(Map::Encode({ .DepthMetres = 2.0f })).DepthMetres, 2.0f, 0.012f);
    const auto bad = Map::Encode({ .DepthMetres = std::numeric_limits<f32>::quiet_NaN(), .Powder = std::numeric_limits<f32>::infinity() });
    EXPECT_EQ(bad.Depth, 0);
    EXPECT_EQ(bad.Powder, 0);
}

TEST(SnowSurfaceMap, RefusesAFrameThatHasNoArea)
{
    auto map = Ref<Map>::Create();
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FALSE(map->Configure(0, 4, {}, { 1, 0 }, { 0, 1 }));
    EXPECT_FALSE(map->Configure(4, 4, {}, { 1, 0 }, { 2, 0 }));
    EXPECT_FALSE(map->Configure(4, 4, { nan, 0 }, { 1, 0 }, { 0, 1 }));
    EXPECT_FALSE(map->SetTarget({}));
    // 65536 squared is 0 in 32 bits: a map that claims cells it does not have.
    EXPECT_FALSE(map->Configure(65536, 65536, {}, { 1, 0 }, { 0, 1 }));
    EXPECT_FALSE(map->Configure(Map::kMaxSide + 1, 4, {}, { 1, 0 }, { 0, 1 }));
    ASSERT_TRUE(map->Configure(4, 4, {}, { 1, 0 }, { 0, 1 }));
    Map::Run run;
    run.Points = { { 0.0f, 0.5f }, { 1.0f, 0.5f } };
    run.HalfWidths = { 0.2f, 0.2f };
    map->SetRuns({ &run, 1 }, 65536);
    EXPECT_EQ(map->GetRunColumns(), 0u);
    EXPECT_LT(map->SampleRun({ 0.5f, 0.5f }).Edge, 0.0f);
    const std::array<Map::Cell, 3> wrong{};
    EXPECT_FALSE(map->SetTarget(wrong));
}

TEST(SnowSurfaceMap, ATurnedMapFindsTheSameCell)
{
    auto map = Ref<Map>::Create();
    // A quarter turn: u runs along +z, v along -x.
    ASSERT_TRUE(map->Configure(4, 4, { 100.0f, 50.0f }, { 0.0f, 40.0f }, { -80.0f, 0.0f }));
    const auto uv = map->ToMap({ 100.0f - 60.0f, 50.0f + 10.0f });
    ASSERT_TRUE(uv);
    EXPECT_NEAR(uv->x, 0.25f, 1e-5f);
    EXPECT_NEAR(uv->y, 0.75f, 1e-5f);
    EXPECT_FALSE(map->ToMap({ 101.0f, 60.0f }));
}

// The snowpack contract: a cell with no snow shows none, whatever lies around it.
// The spline alone gives it a third of its neighbours' depth.
TEST(SnowSurfaceMap, ABareCellAmongDeepOnesStaysBare)
{
    auto map = Mountain();
    TArray<Map::Cell> cells;
    cells.Init(Map::Encode({ .DepthMetres = 2.0f }), 160 * 160);
    cells[80 * 160 + 80] = {};
    ASSERT_TRUE(map->SetTarget({ cells.GetData(), static_cast<sizet>(cells.Num()) }));
    map->Settle();
    EXPECT_LT(map->SampleState(CellCentre(80, 80)).DepthMetres, 1e-6f);
    EXPECT_GT(map->SampleState(CellCentre(81, 80)).DepthMetres, 1.0f);
    EXPECT_NEAR(map->SampleState(CellCentre(20, 20)).DepthMetres, 2.0f, 0.02f);
}

// The same at the map's edge, whatever the ground of that height wears beyond it: the two
// fade into each other outside the map.
TEST(SnowSurfaceMap, ABareCellAtTheEdgeStaysBareBesideASnowyHorizon)
{
    auto map = Mountain();
    TArray<Map::Cell> cells;
    cells.Init(Map::Encode({ .DepthMetres = 2.0f }), 160 * 160);
    for (i32 z = 0; z < 160; ++z)
        for (i32 x = 0; x < 3; ++x)
            cells[z * 160 + x] = {};
    ASSERT_TRUE(map->SetTarget({ cells.GetData(), static_cast<sizet>(cells.Num()) }));
    map->Settle();
    map->SetOutside(0.0f, 1000.0f, { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f }, {});
    const auto depthAt = [&](f32 cellsIn)
    { return map->SampleDepth({ -5000.0f + cellsIn * 62.5f, 400.0f, CellCentre(0, 80).y }); };
    EXPECT_LT(depthAt(0.5f), 1e-6f);
    EXPECT_LT(depthAt(0.0f), 1e-6f);
    f32 last = 0.0f;
    for (f32 out = 0.0f; out <= Map::kOutsideBlendCells; out += 0.125f)
    {
        const f32 depth = depthAt(-out);
        EXPECT_GE(depth, last) << out;
        EXPECT_LT(depth - last, 0.05f) << "a line " << out << " cells past the border";
        last = depth;
    }
    EXPECT_NEAR(last, 0.5f, 1e-4f);
    EXPECT_NEAR(depthAt(-40.0f), 0.5f, 1e-4f);
    EXPECT_NEAR(map->SampleDepth({ CellCentre(20, 20).x, 400.0f, CellCentre(20, 20).y }), 2.0f, 0.02f);
}

// The ground cover redraws its plants when the revision it saw is not the map's.
TEST(SnowSurfaceMap, AReplacedMapNeverHasTheRevisionOfTheOldOne)
{
    const auto filled = [](f32 depth)
    {
        auto map = Mountain();
        TArray<Map::Cell> cells;
        cells.Init(Map::Encode({ .DepthMetres = depth }), 160 * 160);
        EXPECT_TRUE(map->SetTarget({ cells.GetData(), static_cast<sizet>(cells.Num()) }));
        map->Settle();
        return map;
    };
    const auto deep = filled(2.0f);
    auto thin = filled(0.1f);
    EXPECT_NE(deep->GetRevision(), thin->GetRevision());
    const u64 before = thin->GetRevision();
    thin->SetOutside(0.0f, 1000.0f, { 1.0f }, {});
    const u64 after = thin->GetRevision();
    EXPECT_NE(after, before) << "the horizon is part of the shown snow";
    thin->SetOutside(0.0f, 1000.0f, { 1.0f }, {});
    EXPECT_EQ(thin->GetRevision(), after) << "the same horizon again is no change";
}

TEST(SnowSurfaceMap, CoverHasAnOutlineAndNoSnowMeansNone)
{
    EXPECT_FLOAT_EQ(Map::Coverage(0.0f, 0.06f, 0.0f), 0.0f);
    EXPECT_NEAR(Map::Coverage(0.06f, 0.06f, 0.5f), 0.5f, 1e-4f);
    // Half as deep again is covered, half as deep is not: a patch, not a fade.
    EXPECT_FLOAT_EQ(Map::Coverage(0.09f, 0.06f, 0.5f), 1.0f);
    EXPECT_FLOAT_EQ(Map::Coverage(0.03f, 0.06f, 0.5f), 0.0f);
    // The roughest ground is under by three half-cover depths.
    EXPECT_FLOAT_EQ(Map::Coverage(0.18f, 0.06f, 1.0f), 1.0f);
}

TEST(SnowSurfaceMap, ThePictureMovesToTheTargetAndArrives)
{
    auto map = Mountain();
    TArray<Map::Cell> cells;
    cells.Init(Map::Encode({ .DepthMetres = 1.0f, .Powder = 1.0f }), 160 * 160);
    ASSERT_TRUE(map->SetTarget({ cells.GetData(), static_cast<sizet>(cells.Num()) }));
    EXPECT_FALSE(map->IsSettled());
    map->Advance(0.05f);
    EXPECT_EQ(map->GetPresented()[0].Powder, 0) << "less than a step of time shows nothing yet";
    u8 last = 0;
    f32 seconds = 0.05f;
    while (!map->IsSettled() && seconds < 60.0f)
    {
        map->Advance(1.0f / 60.0f);
        seconds += 1.0f / 60.0f;
        ASSERT_GE(map->GetPresented()[0].Powder, last);
        last = map->GetPresented()[0].Powder;
    }
    EXPECT_TRUE(map->IsSettled());
    EXPECT_EQ(map->GetPresented()[0], cells[0]);
    EXPECT_GT(seconds, 0.5f) << "a snowfall must not pop";
    EXPECT_LT(seconds, 6.0f);
}

// A 4 m run on 4.9 m texels: half a texel wide on each side of its line.
TEST(SnowSurfaceMap, ANarrowRunKeepsItsWidthBetweenTexels)
{
    auto map = Mountain();
    Map::Run run;
    run.Points = { { -300.0f, -290.0f }, { 310.0f, 275.0f } };
    run.HalfWidths = { 2.0f, 2.0f };
    map->SetRuns({ &run, 1 });
    const glm::vec2 along = glm::normalize(run.Points[1] - run.Points[0]);
    const glm::vec2 side(-along.y, along.x);
    for (f32 s = 20.0f; s < 800.0f; s += 7.3f)
    {
        const glm::vec2 middle = run.Points[0] + along * s;
        for (const f32 across : { -1.5f, 0.0f, 1.5f })
        {
            const auto read = map->SampleRun(middle + side * across);
            EXPECT_GT(read.Edge, 0.0f) << s << ' ' << across;
            EXPECT_NEAR(read.Lateral, across, 0.02f) << "comb lines need the centre line to the centimetre";
        }
        EXPECT_LT(map->SampleRun(middle + side * 3.0f).Edge, 0.0f) << s;
        EXPECT_LT(map->SampleRun(middle - side * 3.0f).Edge, 0.0f) << s;
    }
}

// Between two runs the nearest centre line changes sides, so the filtered lateral
// distance crosses zero there. Without the edge channel that reads as a run.
TEST(SnowSurfaceMap, NoRunAppearsBetweenTwoRuns)
{
    auto map = Mountain();
    std::array<Map::Run, 2> runs;
    runs[0].Points = { { 0.0f, -200.0f }, { 0.0f, 200.0f } };
    runs[1].Points = { { 26.0f, -200.0f }, { 26.0f, 200.0f } };
    for (auto& run : runs)
        run.HalfWidths = { 6.0f, 6.0f };
    runs[1].Combed = false;
    map->SetRuns(runs);
    for (f32 x = 7.5f; x < 18.5f; x += 0.1f)
        EXPECT_LT(map->SampleRun({ x, 3.7f }).Edge, 0.0f) << x;
    const auto first = map->SampleRun({ 0.0f, 0.0f });
    const auto second = map->SampleRun({ 26.0f, 0.0f });
    EXPECT_GT(first.Edge, 5.0f);
    EXPECT_GT(first.Seed, 0.0f);
    EXPECT_GT(second.Edge, 5.0f);
    EXPECT_LT(second.Seed, 0.0f) << "no machine works the second run";
    // 156 m texels, the run through the centres of one column: it stays on its own line.
    runs[0].Points = { { 78.125f, -2000.0f }, { 78.125f, 2000.0f } };
    map->SetRuns({ runs.data(), 1 }, 64);
    EXPECT_NEAR(map->SampleRun({ 78.125f, 78.125f }).Edge, 6.0f, 0.1f);
    for (f32 x = 90.0f; x < 1200.0f; x += 13.0f)
        EXPECT_LT(map->SampleRun({ x, 78.125f }).Edge, 0.0f) << x;
    map->SetRuns({});
    EXPECT_LT(map->SampleRun({ 0.0f, 0.0f }).Edge, 0.0f);
}

// Texels are widest apart across a diagonal: 14 m, three texels, still separate two
// runs in every direction, and neither run loses ground.
TEST(SnowSurfaceMap, RunsThreeTexelsApartStayApartInEveryDirection)
{
    constexpr f32 kHalf = 6.0f;
    constexpr f32 kGap = 14.65f;
    for (f32 degrees = 0.0f; degrees < 180.0f; degrees += 15.0f)
    {
        const f32 angle = glm::radians(degrees);
        const glm::vec2 along(std::cos(angle), std::sin(angle));
        const glm::vec2 side(-along.y, along.x);
        std::array<Map::Run, 2> runs;
        for (sizet i = 0; i < runs.size(); ++i)
        {
            const glm::vec2 middle = side * (static_cast<f32>(i) * (2.0f * kHalf + kGap));
            runs[i].Points = { middle - along * 200.0f, middle + along * 200.0f };
            runs[i].HalfWidths = { kHalf, kHalf };
        }
        auto map = Mountain();
        map->SetRuns(runs);
        for (f32 s = -40.0f; s < 40.0f; s += 3.3f)
        {
            for (f32 across = kHalf + 1.0f; across < kHalf + kGap - 1.0f; across += 0.25f)
                ASSERT_LT(map->SampleRun(along * s + side * across).Edge, 0.0f) << degrees << " degrees, " << across << " m across";
            for (f32 across = 0.0f; across < kHalf; across += 0.25f)
                ASSERT_NEAR(map->SampleRun(along * s + side * across).Edge, kHalf - across, 0.05f) << degrees << " degrees, " << across << " m across";
        }
    }
}

// The owner saw lines on his pistes (KESTREL, 2027-01-01). One kind: the middle between two runs
// read as a run of its own, now and then, as the direction met the texels.
TEST(SnowSurfaceMap, TheGroundBetweenTwoNearRunsIsNoRun)
{
    constexpr f32 kHalf = 6.0f;
    constexpr f32 kGap = 6.0f;
    for (const f32 degrees : { 0.0f, 17.0f, 40.0f, 75.0f, 130.0f })
    {
        const f32 angle = glm::radians(degrees);
        const glm::vec2 along(std::cos(angle), std::sin(angle));
        const glm::vec2 side(-along.y, along.x);
        std::array<Map::Run, 2> runs;
        for (sizet i = 0; i < runs.size(); ++i)
        {
            const glm::vec2 middle = side * (static_cast<f32>(i) * (2.0f * kHalf + kGap));
            runs[i].Points = { middle - along * 200.0f, middle + along * 200.0f };
            runs[i].HalfWidths = { kHalf, kHalf };
        }
        auto map = Mountain();
        map->SetRuns(runs);
        for (f32 s = -60.0f; s < 60.0f; s += 0.37f)
            ASSERT_LT(map->SampleRun(along * s + side * (kHalf + 0.5f * kGap)).Edge, 0.0f) << degrees << " degrees, " << s << " m along";
    }
}

TEST(SnowSurfaceMap, OnlyARunThatIsCombedHasACombFront)
{
    std::array<Map::Run, 3> runs;
    for (sizet i = 0; i < runs.size(); ++i)
    {
        const f32 x = static_cast<f32>(i) * 60.0f;
        runs[i].Points = { { x, -150.0f }, { x, 150.0f } };
        runs[i].HalfWidths = { 8.0f, 8.0f };
    }
    runs[1].Combed = false;
    runs[2].Combed = false;
    runs[2].Trodden = true;
    auto map = Mountain();
    map->SetRuns(runs);
    EXPECT_EQ(map->GetCombFront().w, 0.0f);
    map->SetCombFront({ 2.0f, 30.0f }, { 1.0f, 0.0f });
    EXPECT_FLOAT_EQ(map->GetCombFront().w, map->SampleRun({ 0.0f, -90.0f }).Seed);
    EXPECT_FLOAT_EQ(map->GetCombFront().y, 30.0f);
    EXPECT_NEAR(map->GetCombFront().z, std::numbers::pi_v<f32> * 0.5f, 1e-5f) << "from +Z to +X";
    for (const f32 x : { 30.0f, 60.0f, 120.0f })
    {
        map->SetCombFront({ x, 30.0f }, { 0.0f, 1.0f });
        EXPECT_EQ(map->GetCombFront().w, 0.0f) << x;
    }
    map->SetCombFront({ 2.0f, 30.0f }, { 0.0f, 1.0f });
    map->ClearCombFront();
    EXPECT_EQ(map->GetCombFront().w, 0.0f);
}

// A lift's track is narrower than a texel: what is taken off between two runs must not cut it short at its own end.
TEST(SnowSurfaceMap, ANarrowTrackReachesItsOwnEnd)
{
    for (const f32 degrees : { 0.0f, 17.0f, 40.0f, 75.0f, 130.0f })
    {
        const glm::vec2 along(std::cos(glm::radians(degrees)), std::sin(glm::radians(degrees)));
        std::array<Map::Run, 1> runs;
        runs[0].Points = { along * -200.0f, glm::vec2(0.0f) };
        runs[0].HalfWidths = { 0.75f, 0.75f };
        auto map = Mountain();
        map->SetRuns(runs);
        EXPECT_GT(map->SampleRun(along * -100.0f).Edge, 0.5f) << degrees << " degrees";
        // The last metre of a track is rounded by the texels; where nothing was put right it was cut at -0.7 to -0.9.
        EXPECT_GT(map->SampleRun(glm::vec2(0.0f)).Edge, -0.1f) << degrees << " degrees";
        EXPECT_LT(map->SampleRun(along * 8.0f).Edge, 0.0f) << degrees << " degrees";
    }
}

TEST(SnowSurfaceMap, GroundOutsideTheMapTakesItsHeightsDepth)
{
    auto map = Mountain();
    map->SetOutside(100.0f, 1500.0f, { 0.0f, 0.0f, 0.2f, 0.4f, 0.8f, 1.2f, 1.6f, 9.0f }, { .Powder = 0.5f, .Canopy = 2.0f });
    EXPECT_FLOAT_EQ(map->SampleOutside(-500.0f), 0.0f);
    EXPECT_NEAR(map->SampleOutside(600.0f), 0.3f, 1e-4f);
    EXPECT_FLOAT_EQ(map->SampleOutside(4000.0f), Map::kMaxDepthMetres);
    EXPECT_NEAR(map->GetOutsideTypical().x, 0.5f, 0.01f);
    EXPECT_FLOAT_EQ(map->GetOutsideTypical().z, 1.0f);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FLOAT_EQ(map->SampleDepth({ 90000.0f, nan, 0.0f }), 0.0f);
    EXPECT_FLOAT_EQ(map->SampleDepth({ 90000.0f, std::numeric_limits<f32>::infinity(), 0.0f }), Map::kMaxDepthMetres);
    EXPECT_NEAR(map->SampleDepth({ nan, 600.0f, 0.0f }), 0.3f, 1e-4f);
}

// Slopes must neither jump at the tile's border nor clip, and alpha must stay the
// square of the slope: the shader takes the difference as lost roughness.
TEST(SnowRelief, EveryLayerTilesAndKeepsItsSlope)
{
    constexpr u32 kSize = 256;
    for (u32 layer = 0; layer < static_cast<u32>(SnowRelief::Layer::Count); ++layer)
    {
        SCOPED_TRACE(layer);
        const auto pixels = SnowRelief::Bake(static_cast<SnowRelief::Layer>(layer), kSize);
        ASSERT_EQ(pixels.Num(), static_cast<i32>(4 * kSize * kSize));
        const auto at = [&](u32 x, u32 y, u32 channel)
        { return static_cast<f64>(glm::unpackHalf1x16(pixels[static_cast<i32>(4 * ((y % kSize) * kSize + x % kSize) + channel)])); };
        f64 inside = 0.0;
        f64 border = 0.0;
        f64 meanX = 0.0;
        f64 meanY = 0.0;
        f64 square = 0.0;
        u32 clipped = 0;
        for (u32 i = 0; i < kSize; ++i)
        {
            for (u32 j = 0; j < kSize; ++j)
            {
                const f64 x = at(j, i, 0);
                const f64 y = at(j, i, 1);
                meanX += x;
                meanY += y;
                square += x * x + y * y;
                ASSERT_NEAR(at(j, i, 3), x * x + y * y, 0.002);
                clipped += at(j, i, 3) >= 0.996;
            }
            border += std::abs(at(kSize, i, 2) - at(kSize - 1, i, 2)) + std::abs(at(i, kSize, 2) - at(i, kSize - 1, 2));
            inside += std::abs(at(kSize / 2, i, 2) - at(kSize / 2 - 1, i, 2)) + std::abs(at(i, kSize / 2, 2) - at(i, kSize / 2 - 1, 2));
        }
        const f64 count = static_cast<f64>(kSize) * kSize;
        // A surface that repeats comes back to its height: its slopes cancel.
        EXPECT_NEAR(meanX / count, 0.0, 0.006);
        EXPECT_NEAR(meanY / count, 0.0, 0.006);
        EXPECT_GT(square / count, 1e-4) << "the layer is flat";
        EXPECT_LT(clipped / count, 0.02);
        EXPECT_LT(border, 2.5 * inside + 64.0) << "a seam at the tile border";
    }
}

TEST(SnowSurfaceShader, RepeatsTheTileSizesAndTheCoverCurve)
{
    const auto surface = ShaderSource("SnowSurface.glsl");
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_TILE_SOFT"), SnowRelief::kTileMetres[0]);
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_TILE_WIND"), SnowRelief::kTileMetres[1]);
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_TILE_TRACKS"), SnowRelief::kTileMetres[2]);
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_TILE_PITS"), SnowRelief::kTileMetres[3]);
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_MAX_SLOPE"), SnowRelief::kMaxSlope);
    EXPECT_FLOAT_EQ(ShaderConstant(surface, "OLO_SNOW_OUTSIDE_BLEND_CELLS"), SnowSurfaceMap::kOutsideBlendCells);
    // SampleDepth(): the two meet beyond the map, never on it.
    EXPECT_NE(surface.find("vec2 beyond = max(max(-uv, uv - 1.0), vec2(0.0)) * cells;"), std::string::npos);
    // Coverage(): the same two noise ends and the same band.
    EXPECT_NE(surface.find("mix(0.15, 1.85, clamp(noise01, 0.0, 1.0))"), std::string::npos);
    EXPECT_NE(surface.find("smoothstep(0.88, 1.12, depth / middle)"), std::string::npos);
    // Bounded the way SampleState is.
    EXPECT_NE(ShaderSource("SnowSurfaceMap.glsl").find("min(cover.x, 1.6 * oloSnowStateTap(cell, cells, 0.0).x)"), std::string::npos);
}

// The drift spreads the simulated depth (issue #2173): 0.5 changes nothing, a groomed run
// keeps what the simulation says, and nothing makes snow where there is none.
TEST(SnowSurfaceShader, TheDriftSpreadsTheSimulatedSnowAndAddsNone)
{
    const auto surface = ShaderSource("SnowSurface.glsl");
    const std::string drifted = "ground.Depth *= exp2(OLO_SNOW_DRIFT_DOUBLINGS * (place.Drift - 0.5) * (1.0 - smoothstep(0.23, 0.46, ground.Groomed)));";
    const auto spread = surface.find(drifted);
    ASSERT_NE(spread, std::string::npos);
    // Bare ground has returned before it, and the cover is worked out after it.
    const auto bare = surface.find("if (ground.Depth <= 0.0)");
    ASSERT_NE(bare, std::string::npos);
    EXPECT_LT(bare, spread);
    EXPECT_GT(surface.find("oloSnowCoverage(ground.Depth, halfCover, roughGround) * shed"), spread);
    EXPECT_NE(surface.find("oloSnowCoverage(ground.Depth, halfCover, roughGround) * shed"), std::string::npos);
    // It slides off by the height map's slope: BothTerrainProgramsProjectTheLayersAsTheTilesWereBaked pins what Footing holds.
    EXPECT_NE(surface.find("smoothstep(holds - outline, holds + outline, place.Footing.y)"), std::string::npos);

    const f32 doublings = ShaderConstant(surface, "OLO_SNOW_DRIFT_DOUBLINGS");
    EXPECT_NEAR(std::exp2(doublings * 0.5f), 4.9f, 0.1f) << "a full gully holds five times what fell";
    // How much snow hides a place is the same from near and far: nothing drawn only from afar adds to it.
    EXPECT_NE(surface.find("float halfCover = u_SnowSurfaceShape.z;"), std::string::npos);
    // A terrain without a form.
    EXPECT_NE(ShaderSource("TerrainRelief.glsl").find("textureGrad(u_TerrainSharesMap, uv, uvDx, uvDy).a : 0.5;"), std::string::npos);
}

// Beyond the last tree the forest is a colour on the ground. Its share of snow is a
// curve fitted to the trees' own rule, integrated here over a crown.
TEST(SnowSurfaceShader, TheFarForestMatchesTheMeanTree)
{
    const auto trees = ShaderSource("FoliageSnow.glsl");
    ASSERT_NE(trees.find("smoothstep(-0.05, 0.90, up)"), std::string::npos);
    ASSERT_NE(trees.find("mix(1.45, 0.52, load)"), std::string::npos);
    ASSERT_NE(trees.find("smoothstep(start - 0.22, start + 0.22, held + 0.9 * (clump - 0.5))"), std::string::npos);
    ASSERT_NE(ShaderSource("SnowSurfaceMap.glsl").find("return load * load * (0.69 - 0.29 * load);"), std::string::npos);
    for (const f32 load : { 0.0f, 0.15f, 0.3f, 0.5f, 0.7f, 0.9f, 1.0f })
    {
        // What a conifer shows from a little above: sides from 25 degrees facing down
        // to 74 facing up, more of the steep ones, and half of the undersides hidden.
        f64 sum = 0.0;
        f64 weight = 0.0;
        for (i32 i = -25; i < 75; ++i)
        {
            const f32 lean = glm::radians(static_cast<f32>(i));
            const f32 up = std::sin(lean);
            const f32 area = std::cos(lean) * (i < 0 ? 0.5f : 1.0f);
            for (i32 c = 0; c < 9; ++c)
            {
                const f32 clump = 0.1f + 0.1f * static_cast<f32>(c);
                const f32 held = glm::smoothstep(-0.05f, 0.90f, up);
                const f32 start = std::lerp(1.45f, 0.52f, load);
                sum += area * 0.92f * glm::smoothstep(0.0f, 0.10f, load) * glm::smoothstep(0.02f, 0.30f, held) *
                       glm::smoothstep(start - 0.22f, start + 0.22f, held + 0.9f * (clump - 0.5f));
                weight += area;
            }
        }
        const f32 forest = load * load * (0.69f - 0.29f * load);
        EXPECT_NEAR(sum / weight, forest, 0.03) << "load " << load;
    }
}

// Snow on stone lies by slope: the first dusting on ledges only, a deep winter on all but
// the walls, and always more on the flatter side.
TEST(SnowSurfaceShader, StoneHoldsSnowOnItsLedgesAndNotOnItsWalls)
{
    const auto source = ShaderSource("FoliageSnow.glsl");
    ASSERT_NE(source.find("float hold = mix(1.02, 0.62, load);"), std::string::npos);
    ASSERT_NE(source.find("smoothstep(hold - 0.09, hold + 0.09, up + 0.16 * (drift - 0.5))"), std::string::npos);
    const auto cover = [](f32 load, f32 degrees, f32 drift = 0.5f)
    {
        const f32 hold = std::lerp(1.02f, 0.62f, load);
        return glm::smoothstep(0.0f, 0.10f, load) *
               glm::smoothstep(hold - 0.09f, hold + 0.09f, std::cos(glm::radians(degrees)) + 0.16f * (drift - 0.5f));
    };
    EXPECT_FLOAT_EQ(cover(0.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(cover(0.25f, 35.0f), 0.0f);
    EXPECT_GT(cover(0.25f, 5.0f), 0.5f);
    EXPECT_GT(cover(1.0f, 40.0f), 0.95f);
    for (const f32 drift : { 0.0f, 0.5f, 1.0f })
        EXPECT_FLOAT_EQ(cover(1.0f, 65.0f, drift), 0.0f);
    for (const f32 load : { 0.2f, 0.5f, 1.0f })
        for (f32 degrees = 5.0f; degrees <= 90.0f; degrees += 5.0f)
            EXPECT_LE(cover(load, degrees), cover(load, degrees - 5.0f)) << load << ' ' << degrees;
}

TEST(SnowSurfaceSettings, TheSceneKeepsEveryFieldAndRefusesBadNumbers)
{
    auto scene = Scene::Create();
    auto& surface = scene->GetSnowSettings().Surface;
    surface.Enabled = true;
    surface.Powder = { glm::vec3(0.1f, 0.2f, 0.3f), 0.41f, 0.51f };
    surface.Packed = { glm::vec3(0.2f, 0.3f, 0.4f), 0.42f, 0.52f };
    surface.Groomed = { glm::vec3(0.3f, 0.4f, 0.5f), 0.43f, 0.53f };
    surface.Tracked = { glm::vec3(0.4f, 0.5f, 0.6f), 0.44f, 0.54f };
    surface.Ice = { glm::vec3(0.5f, 0.6f, 0.7f), 0.45f, 0.55f };
    surface.Wet = { glm::vec3(0.6f, 0.7f, 0.8f), 0.46f, 0.56f };
    surface.SlopeStart = 0.7f;
    surface.SlopeFull = 0.4f;
    surface.HalfCoverDepth = 0.08f;
    surface.WindDirectionDegrees = 33.0f;
    surface.CorduroySpacing = 0.05f;
    surface.GroomerWidth = 4.5f;
    surface.TreeSnow = 0.75f;
    surface.TreeAlbedo = glm::vec3(0.7f, 0.8f, 0.9f);
    const std::string text = SceneSerializer(scene).SerializeToYAML();
    auto loaded = Scene::Create();
    ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(text));
    EXPECT_EQ(loaded->GetSnowSettings().Surface, surface);

    auto root = YAML::Load(text);
    root["SnowSettings"]["Surface"]["SlopeStart"] = ".nan";
    root["SnowSettings"]["Surface"]["SlopeFull"] = "0.95";
    root["SnowSettings"]["Surface"]["GroomerWidth"] = "0";
    std::stringstream broken;
    broken << root;
    auto guarded = Scene::Create();
    ASSERT_TRUE(SceneSerializer(guarded).DeserializeFromYAML(broken.str()));
    const auto& read = guarded->GetSnowSettings().Surface;
    EXPECT_FLOAT_EQ(read.SlopeStart, SnowSurfaceSettings{}.SlopeStart);
    EXPECT_LT(read.SlopeFull, read.SlopeStart);
    EXPECT_GE(read.GroomerWidth, 1.0f);
}
