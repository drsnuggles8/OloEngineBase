// OLO_TEST_LAYER: Functional
// The mountain's snow as the player sees it (#2165): what each kind of snow maps to, that the
// picture holds the simulated depth where the simulation has it, and that showing it changes nothing.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace ConstructionFixture;
        using namespace OloEngine;

        constexpr f32 kSide = 256.0f;
        constexpr f32 kCell = kSide / static_cast<f32>(Snow::kResolution);

        void StartValley(Scene& scene, f32 side = kSide, const std::string& heights = {}, f32 heightScale = 1.0f)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Mountain");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = side;
            if (!heights.empty())
            {
                surface.m_WorldSizeZ = side;
                surface.m_HeightScale = heightScale;
                surface.m_HeightmapPath = heights;
            }
            terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true, {} });
            terrain.AddComponent<KestrelWeatherComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000;
            Clock::Ensure(scene).StartYear = 1970;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            clock.DriveTimeOfDay = false;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(scene), nullptr);
        }

        Snow::Field& Mountain(Scene& scene)
        {
            return Simulation::WorldEntity(scene).GetComponent<KestrelSnowpackComponent>().Mountain;
        }

        Snowpack::Column& ColumnAt(Snow::Field& field, i32 x, i32 z)
        {
            field.Refine(z / Snowpack::Grid::kSide * Snow::kTiles + x / Snowpack::Grid::kSide);
            return field.Grid[field.Grid.Index(x, z)].Snow;
        }

        glm::vec2 Centre(i32 x, i32 z)
        {
            return (glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) + 0.5f) * kCell;
        }

        // 10 km of ridges and side valleys that run across the tiles, never along them.
        void StartRidges(Scene& scene, std::string_view name)
        {
            constexpr u32 kPosts = 257;
            TArray<f32> heights;
            for (u32 z = 0; z < kPosts; ++z)
                for (u32 x = 0; x < kPosts; ++x)
                {
                    const glm::vec2 at = glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) / static_cast<f32>(kPosts - 1);
                    heights.Add(0.5f + 0.3f * std::sin(17.0f * at.x + 11.0f * at.y) + 0.15f * std::sin(9.0f * at.x - 23.0f * at.y));
                }
            const auto path = FreshTempDir(std::string(name)) / "ridges.png";
            FString error;
            ASSERT_TRUE(WriteHeightmapPng16(path, kPosts, heights, error)) << error.ToView();
            ASSERT_NO_FATAL_FAILURE(StartValley(scene, 10'000.0f, path.generic_string(), 1'200.0f));
        }

        Weather::TerrainClimate PlaceOf(const Scene& scene, f32 cellX, f32 cellZ)
        {
            return Weather::SampleTerrainUV(*Weather::Find(scene)->Microclimate, glm::vec2(cellX, cellZ) / static_cast<f32>(Snow::kResolution));
        }

        // The largest step from one cell to the next in what the renderer is given, in 255ths,
        // over every channel that belongs to the snow and not to a run.
        i32 LargestStep(const SnowSurfaceMap& map)
        {
            const auto cells = map.GetPresented();
            i32 largest = 0;
            const auto compare = [&](const SnowSurfaceMap::Cell& a, const SnowSurfaceMap::Cell& b)
            {
                for (const auto channel : { &SnowSurfaceMap::Cell::Depth, &SnowSurfaceMap::Cell::Powder, &SnowSurfaceMap::Cell::Wet,
                                            &SnowSurfaceMap::Cell::Ice, &SnowSurfaceMap::Cell::Wind, &SnowSurfaceMap::Cell::Canopy })
                    largest = std::max(largest, std::abs(static_cast<i32>(a.*channel) - static_cast<i32>(b.*channel)));
            };
            for (i32 z = 0; z < Snow::kResolution; ++z)
                for (i32 x = 0; x < Snow::kResolution; ++x)
                {
                    const auto& cell = cells[static_cast<sizet>(z * Snow::kResolution + x)];
                    if (x > 0)
                        compare(cell, cells[static_cast<sizet>(z * Snow::kResolution + x - 1)]);
                    if (z > 0)
                        compare(cell, cells[static_cast<sizet>((z - 1) * Snow::kResolution + x)]);
                }
            return largest;
        }

        // Every kind of snow the player is told about, as a column of the simulation.
        struct Example
        {
            Snow::Quality Is;
            Snowpack::Column Column;
            i32 Wear;
        };
        const std::array<Example, 7> kExamples{ {
            { Snow::Quality::Bare, {}, 0 },
            { Snow::Quality::Powder, { .Fresh = 20'000, .Old = 60'000 }, 0 },
            { Snow::Quality::Packed, { .Old = 90'000, .OldDensity = 260 }, 40 },
            { Snow::Quality::Crud, { .Old = 90'000, .OldDensity = 350 }, 500 },
            { Snow::Quality::Ice, { .Old = 90'000, .Crust = 4'000, .OldDensity = 300 }, 0 },
            { Snow::Quality::Slush, { .Old = 90'000, .Liquid = 5'000, .OldDensity = 320 }, 0 },
            { Snow::Quality::Wet, { .Old = 90'000, .Liquid = 1'800, .OldDensity = 320 }, 0 },
        } };
    } // namespace

    TEST(KestrelWinterLook, EachQualityLooksLikeItself)
    {
        for (const auto& example : kExamples)
        {
            SCOPED_TRACE(static_cast<int>(example.Is));
            ASSERT_EQ(Snow::Classify(example.Column, example.Wear), example.Is) << "the example is not what it claims";
            const auto look = WinterLook::Look(example.Column, example.Wear, 0);
            EXPECT_FLOAT_EQ(look.DepthMetres, static_cast<f32>(example.Column.DepthMm()) * 0.001f);
            EXPECT_EQ(look.Powder > 0.6f, example.Is == Snow::Quality::Powder) << look.Powder;
            EXPECT_EQ(look.Worn > 0.5f, example.Is == Snow::Quality::Crud) << look.Worn;
            EXPECT_EQ(look.Ice > 0.6f, example.Is == Snow::Quality::Ice) << look.Ice;
            EXPECT_EQ(look.Wet > 0.5f, example.Is == Snow::Quality::Slush || example.Is == Snow::Quality::Wet) << look.Wet;
        }
        // The groomer's mark: a base packed past what weather does, and no wear.
        const Snowpack::Column packed{ .Old = 90'000, .OldDensity = 320 };
        EXPECT_GT(WinterLook::Look(packed, 0, 0).Groomed, 0.95f);
        EXPECT_LT(WinterLook::Look(packed, 500, 0).Groomed, 0.05f) << "a day's skiing wipes the comb lines out";
        EXPECT_FLOAT_EQ(WinterLook::Look({ .Old = 90'000, .OldDensity = Snow::kAlpine.ColdDensity }, 0, 0).Groomed, 0.0f);
    }

    TEST(KestrelWinterLook, TreesTakeANewSnowfallAndLoseItToTimeAndThaw)
    {
        Snowpack::Column snow{ .Old = 90'000, .OldDensity = 260, .Temperature = -60, .DryHours = 200 };
        const auto load = [&]
        { return WinterLook::Look(snow, 0, 0).Canopy; };
        const f32 before = load();
        EXPECT_GT(before, 0.05f) << "deep cold keeps something on the boughs";
        EXPECT_LT(before, 0.25f);
        const Snowpack::Forcing storm{ .Snow = 2'000, .Air = -60 };
        for (i32 hour = 0; hour < 10; ++hour)
            (void)Snowpack::AdvanceHour(snow, storm, Snow::kAlpine);
        const f32 after = load();
        EXPECT_GT(after, 0.9f);
        f32 last = after;
        for (i32 day = 0; day < 3; ++day)
        {
            for (i32 hour = 0; hour < 24; ++hour)
                (void)Snowpack::AdvanceHour(snow, { .Air = -40 }, Snow::kAlpine);
            EXPECT_LT(load(), last) << "day " << day;
            last = load();
        }
        Snowpack::Column thaw{ .Fresh = 20'000, .Old = 90'000, .Liquid = 4'000 };
        EXPECT_LT(WinterLook::Look(thaw, 0, 0).Canopy, 0.25f);
    }

    using KestrelWinterLookScene = KestrelSceneTest;

    // The issue's spot checks: the drawn depth at five places is the simulated one, and the
    // two bare ones carry no cover at all although snow lies beside them.
    TEST_F(KestrelWinterLookScene, FiveSpotsShowTheSimulatedDepth)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        auto& field = Mountain(*m_Scene);
        struct Spot
        {
            i32 X, Z, Millimetres;
        };
        constexpr std::array<Spot, 5> spots{ { { 21, 21, 1'200 }, { 61, 45, 0 }, { 89, 89, 90 }, { 121, 29, 400 }, { 141, 141, 0 } } };
        // Snow everywhere in a gentle gradient, so a smooth read has something true to hit.
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Old = 60'000, .OldDensity = 250 };
        for (const Spot& spot : spots)
            // Wide enough for the spot's tile and all around it: snow passes over between tiles (#2240).
            for (i32 dz = -10; dz <= 10; ++dz)
                for (i32 dx = -10; dx <= 10; ++dx)
                    ColumnAt(field, spot.X + dx, spot.Z + dz) = spot.Millimetres > 0 ? Snowpack::Column{ .Old = spot.Millimetres * 250, .OldDensity = 250 } : Snowpack::Column{};
        ++field.Revision;
        WinterLook::Present(*m_Scene, 0.016f);
        const auto& map = m_Scene->GetSnowSurface();
        ASSERT_TRUE(map);
        for (const Spot& spot : spots)
        {
            const auto shown = map->SampleState(Centre(spot.X, spot.Z));
            const f32 simulated = static_cast<f32>(field.Grid[field.Grid.Index(spot.X, spot.Z)].Snow.DepthMm()) * 0.001f;
            EXPECT_NEAR(shown.DepthMetres, simulated, 0.01f) << spot.X << ", " << spot.Z;
            EXPECT_EQ(SnowSurfaceMap::Coverage(shown.DepthMetres, 0.06f, 0.0f) > 0.0f, spot.Millimetres > 0);
        }
        EXPECT_GT(map->SampleState(Centre(76, 45)).DepthMetres, 0.1f) << "the bare spot must have snow next to it";
    }

    // Snow must not end in a straight line where two tiles meet (#2240). Worst case: each tile is
    // bare or deep under powder, some are split and some are not.
    void ExpectNoCellJumpsFromTheNext(Scene& scene)
    {
        constexpr i32 kLimit = 100; // of 255, which is what two such tiles differ by
        auto& field = Mountain(scene);
        const Snowpack::Column deep{ .Fresh = 40'000, .Old = 400'000, .OldDensity = 250 };
        for (i32 tile = 0; tile < Snow::kSectors; ++tile)
        {
            const u32 dice = static_cast<u32>(tile) * 2654435761u >> 16;
            field.Grid[tile].Snow = dice % 2 == 0 ? deep : Snowpack::Column{};
            if (dice % 3 == 0)
                field.Refine(tile); // its cells start as copies, as in the game
        }
        ++field.Revision;
        WinterLook::Present(scene, 0.016f);
        const auto map = scene.GetSnowSurface();
        ASSERT_TRUE(map);
        i32 lowest = 255;
        i32 highest = 0;
        for (const auto& cell : map->GetPresented())
        {
            lowest = std::min<i32>(lowest, cell.Canopy);
            highest = std::max<i32>(highest, cell.Canopy);
        }
        EXPECT_LT(lowest, 40) << "no bare place is left, so the snow was only smeared";
        EXPECT_GT(highest, 215);
        const i32 step = LargestStep(*map);
        std::cout << "[WinterLook] largest step " << step << " of 255\n";
        EXPECT_LE(step, kLimit);
    }

    TEST_F(KestrelWinterLookScene, NoCellJumpsFromTheNextWhereTilesDiffer)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        ExpectNoCellJumpsFromTheNext(*m_Scene);
    }

    TEST_F(KestrelWinterLookScene, NoCellJumpsFromTheNextOnSteepRidges)
    {
        ASSERT_NO_FATAL_FAILURE(StartRidges(*m_Scene, "WinterLookSteps"));
        ExpectNoCellJumpsFromTheNext(*m_Scene);
    }

    // Between the tiles the snow line follows the mountain. The truth here is a snowpack that knows
    // every cell; the simulation has it only where a tile is split.
    TEST_F(KestrelWinterLookScene, BetweenTilesSnowFollowsHeightAndSlope)
    {
        ASSERT_NO_FATAL_FAILURE(StartRidges(*m_Scene, "WinterLookRidges"));
        auto& field = Mountain(*m_Scene);
        const auto truth = [&](f32 cellX, f32 cellZ)
        {
            const auto place = PlaceOf(*m_Scene, cellX, cellZ);
            const f32 metres = (place.GroundAbsoluteY - 600.0f) / 250.0f + 1.5f * place.Local.Downslope.y;
            return std::clamp(metres, 0.0f, 2.0f);
        };
        for (i32 tile = 0; tile < Snow::kSectors; tile += 3)
            field.Refine(tile);
        for (auto& cell : field.Grid.Cells())
        {
            const f32 half = 0.5f * static_cast<f32>(cell.Width);
            cell.Snow = { .Old = static_cast<i32>(truth(static_cast<f32>(cell.X) + half, static_cast<f32>(cell.Z) + half) * 1'000.0f) * 250, .OldDensity = 250 };
        }
        ++field.Revision;
        WinterLook::Present(*m_Scene, 0.016f);
        const auto cells = m_Scene->GetSnowSurface()->GetPresented();
        f64 shownError = 0.0;
        f64 paintedError = 0.0; // had each tile kept its own flat value
        i32 shownWrong = 0;
        i32 paintedWrong = 0;
        for (i32 z = 0; z < Snow::kResolution; ++z)
            for (i32 x = 0; x < Snow::kResolution; ++x)
            {
                const f32 real = truth(static_cast<f32>(x) + 0.5f, static_cast<f32>(z) + 0.5f);
                const f32 shown = SnowSurfaceMap::Decode(cells[static_cast<sizet>(z * Snow::kResolution + x)]).DepthMetres;
                const f32 painted = static_cast<f32>(field.Grid[field.Grid.Index(x, z)].Snow.DepthMm()) * 0.001f;
                shownError += std::abs(shown - real);
                paintedError += std::abs(painted - real);
                shownWrong += (shown > 0.06f) != (real > 0.06f) ? 1 : 0;
                paintedWrong += (painted > 0.06f) != (real > 0.06f) ? 1 : 0;
            }
        std::cout << "[WinterLook] error " << shownError / cells.size() << " m, flat tiles " << paintedError / cells.size()
                  << " m; cells on the wrong side of the snow line " << shownWrong << ", flat tiles " << paintedWrong
                  << "; largest step " << LargestStep(*m_Scene->GetSnowSurface()) << '\n';
        ASSERT_GT(paintedWrong, 500) << "the snow line crosses too few tiles to prove anything";
        EXPECT_LT(shownError, 0.45 * paintedError);
        EXPECT_LT(shownWrong, 0.5 * paintedWrong);
    }

    TEST_F(KestrelWinterLookScene, ShowingTheSnowChangesNeitherTheWorldNorItsDigest)
    {
        WinterLook::Present(*m_Scene, 0.016f);
        EXPECT_FALSE(m_Scene->GetSnowSurface()) << "a world without a snowpack shows no map";
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        auto& field = Mountain(*m_Scene);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = kExamples[static_cast<sizet>(i) % kExamples.size()].Column;
        ++field.Revision;
        const auto digest = StateDigest::Compute(*m_Scene);
        const auto entities = m_Scene->GetAllEntitiesWith<IDComponent>().size();
        const u64 revision = field.Revision;
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        for (i32 frame = 0; frame < 120; ++frame)
            WinterLook::Present(*m_Scene, 1.0f / 60.0f);
        EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*m_Scene), save);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);
        EXPECT_EQ(m_Scene->GetAllEntitiesWith<IDComponent>().size(), entities);
        EXPECT_EQ(field.Revision, revision);
    }

    TEST_F(KestrelWinterLookScene, ASnowfallEasesInAndAJumpDoesNot)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        auto& field = Mountain(*m_Scene);
        // The hours below pass without the simulation that would record their wind.
        field.WindHistory.SetNum(Snow::kHistoryHours * Snow::kSectors);
        WinterLook::Present(*m_Scene, 0.016f);
        const auto map = m_Scene->GetSnowSurface();
        const auto fall = [&](i32 mass, u64 hours)
        {
            for (i32 i = 0; i < field.Grid.Size(); ++i)
                field.Grid[i].Snow = { .Fresh = mass };
            field.Hours += hours;
            ++field.Revision;
            WinterLook::Present(*m_Scene, 1.0f / 60.0f);
        };
        fall(10'000, 1);
        EXPECT_LT(map->SampleState({ 100.0f, 100.0f }).DepthMetres, 0.01f);
        for (i32 frame = 0; frame < 600; ++frame)
            WinterLook::Present(*m_Scene, 1.0f / 60.0f);
        EXPECT_NEAR(map->SampleState({ 100.0f, 100.0f }).DepthMetres, 0.1f, 0.005f);
        fall(50'000, 24 * 7);
        EXPECT_NEAR(map->SampleState({ 100.0f, 100.0f }).DepthMetres, 0.5f, 0.01f);
        EXPECT_EQ(m_Scene->GetSnowSurface(), map) << "the map is kept, not rebuilt";
    }

    TEST_F(KestrelWinterLookScene, ARunIsCombedOnlyAfterItsNightShiftAndStaysOnTheGroundThroughARebase)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        auto& scene = *m_Scene;
        PisteNetwork::TrailCommand run;
        run.Work = ContentRef::FromId("kestrel.work.trail");
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        run.Name = { 'R', 'i', 'd', 'g', 'e' };
        run.Count = 2;
        run.Points = { PisteNetwork::Point{ 4000, 3000 }, { 4000, 9000 } };
        run.WidthsCm = { 600, 600 };
        run.QuotedCost = C::GetTrailPreview(scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ 1 }));
        auto& field = Mountain(scene);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Fresh = 60'000 };
        ++field.Revision;
        WinterLook::Present(scene, 0.3f);
        const auto map = scene.GetSnowSurface();
        auto at = map->SampleRun({ 40.0f, 60.0f });
        EXPECT_NEAR(at.Edge, 3.0f, 0.1f);
        EXPECT_LT(at.Seed, 0.0f) << "nobody has groomed it yet";
        EXPECT_LT(map->SampleRun({ 44.0f, 60.0f }).Edge, 0.0f);

        Snow::Groom(scene, field, CalendarConfig{}, 16 * 3600 + 1800);
        ASSERT_GT(field.Operations[0].Units, 0);
        for (i32 frame = 0; frame < 600; ++frame)
            WinterLook::Present(scene, 1.0f / 60.0f);
        at = map->SampleRun({ 40.0f, 60.0f });
        EXPECT_GT(at.Seed, 0.0f);
        // The first crew packs 16 cells a night, here the top of the run.
        EXPECT_GT(map->SampleState(Centre(25, 19)).Groomed, 0.8f);
        EXPECT_LT(map->SampleState({ 40.0f, 60.0f }).Groomed, 0.1f) << "the night ended before the crew came this far";
        // The run keeps its own edge: grooming is never spread to the snow beside it (#2240).
        i32 groomed = 0;
        for (i32 z = 0; z < Snow::kResolution; ++z)
            for (i32 x = 0; x < Snow::kResolution; ++x)
            {
                const i32 index = field.Grid.Index(x, z);
                const auto own = SnowSurfaceMap::Encode(WinterLook::Look(field.Grid[index].Snow, field.Wear[index], 0));
                const auto shown = map->GetPresented()[static_cast<sizet>(z * Snow::kResolution + x)];
                EXPECT_EQ(shown.Groomed, own.Groomed) << x << ", " << z;
                EXPECT_EQ(shown.Worn, own.Worn) << x << ", " << z;
                groomed += own.Groomed > 0 ? 1 : 0;
            }
        EXPECT_EQ(groomed, field.Operations[0].Units);

        const glm::vec2 heights = map->GetOutsideRange();
        scene.RebaseOrigin({ 100.0f, 25.0f, -60.0f });
        WinterLook::Present(scene, 1.0f / 60.0f);
        const glm::vec3 moved = scene.AbsoluteToRebased({ 40.0f, 0.0f, 60.0f });
        EXPECT_NEAR(map->SampleRun({ moved.x, moved.z }).Edge, 3.0f, 0.1f);
        ASSERT_GT(std::abs(moved.y), 1.0f);
        EXPECT_NEAR(map->GetOutsideRange().x, heights.x + moved.y, 0.01f) << "the horizon's snow line stayed behind";
        EXPECT_NEAR(map->GetOutsideRange().y, heights.y + moved.y, 0.01f);
    }

    TEST_F(KestrelWinterLookScene, ADemolishedLiftTakesItsTrackWithItAtOnce)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        auto& scene = *m_Scene;
        auto sites = scene.GetAllEntitiesWith<KestrelConstructionComponent>();
        ASSERT_NE(sites.begin(), sites.end());
        auto& site = sites.get<KestrelConstructionComponent>(*sites.begin());
        Construction::Record tow;
        tow.Id = 7;
        tow.Asset = 70;
        tow.Kind = C::Kind::Lift;
        tow.Present = true;
        tow.Status = Construction::Lifecycle::Green;
        tow.Definition = FString("kestrel.lift.rope_tow");
        tow.Shape.Points = { glm::vec2(40, 30), glm::vec2(40, 120) };
        site.Records.Add(tow);
        ++site.Revision;
        auto& field = Mountain(scene);
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Old = 90'000, .OldDensity = 330 };
        ++field.Revision;
        field.Operations.Add({ .Id = 7, .Kind = Snow::Service::Track, .Result = Snow::Outcome::Packed, .Units = 90 });
        const auto track = [&]
        {
            // Long enough for the map to be built again.
            for (i32 frame = 0; frame < 8; ++frame)
                WinterLook::Present(scene, 0.25f);
            for (f32 x = 34.0f; x < 46.0f; x += 0.25f)
                if (const auto run = scene.GetSnowSurface()->SampleRun({ x, 75.0f }); run.Edge > 0.0f && run.Seed > 1.5f)
                    return true;
            return false;
        };
        EXPECT_TRUE(track());
        const u64 map = Overlays::Revision(scene, Overlays::Kind::SnowQuality);
        // The clock stands still: nothing but the record changes.
        site.Records.Last().Present = false;
        ++site.Revision;
        EXPECT_FALSE(track());
        EXPECT_NE(Overlays::Revision(scene, Overlays::Kind::SnowQuality), map) << "the quality map is drawn again";
    }

    // Every load counts its snowpack's revision from the start, so two games loaded one after the
    // other have the same one. The second must not wear the first one's snow, paused or not.
    TEST_F(KestrelWinterLookScene, ALoadedGameNeverShowsTheSnowOfTheOneBefore)
    {
        ASSERT_NO_FATAL_FAILURE(StartValley(*m_Scene));
        const auto save = [&](const Snowpack::Column& everywhere)
        {
            auto& field = Mountain(*m_Scene);
            for (i32 i = 0; i < field.Grid.Size(); ++i)
                field.Grid[i].Snow = everywhere;
            ++field.Revision;
            return SaveGameSerializer::CaptureSceneState(*m_Scene);
        };
        const auto snowy = save({ .Fresh = 60'000 });
        const auto bare = save({});
        const auto depthAfter = [&](const std::vector<u8>& game)
        {
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, game));
            WinterLook::Present(*m_Scene, 0.0f);
            const auto& map = m_Scene->GetSnowSurface();
            EXPECT_TRUE(map);
            return map ? map->SampleState({ 100.0f, 100.0f }).DepthMetres : -1.0f;
        };
        EXPECT_NEAR(depthAfter(snowy), 0.6f, 0.01f);
        const u64 revision = Mountain(*m_Scene).Revision;
        EXPECT_NEAR(depthAfter(bare), 0.0f, 1e-6f);
        EXPECT_EQ(Mountain(*m_Scene).Revision, revision) << "the two games differ in revision, so this test proves nothing";
        EXPECT_NEAR(depthAfter(snowy), 0.6f, 0.01f);
    }

    // The game's own scene shows simulated snow, and no material under it is white (#2165).
    TEST_F(KestrelWinterLookScene, TheStartSceneUsesTheMapOverSnowFreeGround)
    {
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        const auto& snow = m_Scene->GetSnowSettings();
        EXPECT_TRUE(snow.Surface.Enabled);
        EXPECT_FALSE(snow.Enabled) << "the procedural cover would whiten every roof and skier by height";
        auto mountain = m_Scene->TryGetEntityWithUUID(UUID(173000000000003ull));
        ASSERT_TRUE(mountain);
        const auto& material = mountain->GetComponent<TerrainComponent>().m_Material;
        ASSERT_TRUE(material);
        for (u32 layer = 0; layer < material->GetLayerCount(); ++layer)
        {
            const auto& ground = material->GetLayer(layer);
            // A layer's colour tints its texture, so what lies on the ground is the product.
            i32 width = 0;
            i32 height = 0;
            i32 channels = 0;
            const auto file = (ProjectDirectory() / ground.AlbedoPath.ToStdString()).string();
            stbi_uc* pixels = stbi_load(file.c_str(), &width, &height, &channels, 3);
            ASSERT_NE(pixels, nullptr) << file;
            glm::dvec3 mean(0.0);
            for (i32 pixel = 0; pixel < width * height; ++pixel)
                mean += glm::dvec3(pixels[pixel * 3], pixels[pixel * 3 + 1], pixels[pixel * 3 + 2]) / 255.0;
            stbi_image_free(pixels);
            mean *= glm::dvec3(ground.BaseColor) / static_cast<f64>(width * height);
            EXPECT_LT(std::max({ mean.r, mean.g, mean.b }), 0.5) << ground.Name.ToStdString();
        }
    }

    // Far snow cover must agree with the near view: neither TerrainOpenGround's view-distance
    // blend (40-120 m) nor TerrainRelief's view-distance normal (60-320 m / 300-2500 m) may
    // change the snow's footing normal or stand height, or rocks and dirt punch out of snow
    // far away and disappear when zooming in.
    TEST(KestrelWinterLook, SnowCoverDoesNotDependOnViewDistanceOpenGroundOrRelief)
    {
        const auto readShader = [](const char* relative) -> std::string
        {
            const auto path = ProjectDirectory().parent_path() / "assets/shaders" / relative;
            std::ifstream file(path);
            EXPECT_TRUE(file) << path;
            std::stringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        };

        const std::string openGround = readShader("include/TerrainOpenGround.glsl");
        EXPECT_EQ(openGround.find("footing ="), std::string::npos)
            << "TerrainOpenGround is gated by viewDistance (40-120 m) and must not alter snow footing";
        EXPECT_EQ(openGround.find("stand ="), std::string::npos)
            << "TerrainOpenGround is gated by viewDistance (40-120 m) and must not alter snow stand height";

        for (const char* program : { "Terrain_PBR.glsl", "Terrain_GBuffer.glsl" })
        {
            const std::string source = readShader(program);
            EXPECT_NE(source.find("OloSnowPlace snowPlace = OloSnowPlace(layerN,"), std::string::npos)
                << program << " must seed snowPlace.Footing from the distance-invariant heightmap normal layerN";
            EXPECT_EQ(source.find("OloSnowPlace snowPlace = OloSnowPlace(geometricN,"), std::string::npos)
                << program << " must not seed snowPlace.Footing from view-distance-dependent geometricN (surveyedNormal)";
            EXPECT_EQ(source.find("snowPlace.Footing, snowPlace.Stand"), std::string::npos)
                << program << " must not let oloTerrainApplyOpenGround overwrite snowPlace.Footing or Stand";
        }
    }

    // A low sun showed a smooth highlight over the whole slope, like plastic, and burnt out on a
    // crust (playtest of 31 December, point 1). Snow is crystals: they light up one by one.
    TEST(KestrelWinterLook, SnowGlintsInSteadyPointsInsteadOfShiningLikePlastic)
    {
        const auto readShader = [](const char* relative) -> std::string
        {
            const auto path = ProjectDirectory().parent_path() / "assets/shaders" / relative;
            std::ifstream file(path);
            EXPECT_TRUE(file) << path;
            std::stringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        };
        const auto numbersAfter = [](const std::string& source, std::string_view start)
        {
            std::vector<f32> numbers;
            const auto at = source.find(start);
            EXPECT_NE(at, std::string::npos) << start;
            if (at == std::string::npos)
                return numbers;
            const std::string line = source.substr(at + start.size(), source.find('\n', at) - at - start.size());
            for (sizet c = 0; c < line.size();)
            {
                if (!std::isdigit(static_cast<unsigned char>(line[c])))
                {
                    ++c;
                    continue;
                }
                sizet used = 0;
                numbers.push_back(std::stof(line.substr(c), &used));
                c += used;
            }
            return numbers;
        };

        // Every kind of snow of the game loses nearly all of the smooth highlight, the crust too.
        const auto gloss = numbersAfter(readShader("include/TerrainLayerSampling.glsl"), "float snow = oloSnowLayerMapped() ? snowWeight * mix(");
        ASSERT_GE(gloss.size(), 4u);
        const YAML::Node scene = YAML::LoadFile((ProjectDirectory() / "Assets/Scenes/KestrelStart.olo").string());
        for (const char* kind : { "Powder", "Packed", "Groomed", "Tracked", "Ice", "Wet" })
        {
            const f32 roughness = scene["SnowSettings"]["Surface"][kind]["Roughness"].as<f32>();
            EXPECT_GE(glm::mix(gloss[0], gloss[1], glm::smoothstep(gloss[2], gloss[3], roughness)), 0.9f) << kind;
        }
        for (const char* program : { "Terrain_PBR.glsl", "Terrain_GBuffer.glsl" })
            EXPECT_NE(readShader(program).find("oloTerrainMatte(canopyCover, crownSnow, snowWeight, roughness)"), std::string::npos) << program;

        // Relief too small for a pixel comes back as roughness, as strong as it was: the square of its slopes.
        const std::string surface = readShader("include/SnowSurface.glsl");
        const auto soft = numbersAfter(surface, "float softShare = mix(");
        const auto broad = numbersAfter(surface, "slope += softness * (softShare * soft.xy + ");
        const auto fine = numbersAfter(surface, "float fineShare = ");
        const auto lostSlope = numbersAfter(surface, "lost += softness * softness * (");
        ASSERT_EQ(lostSlope.size(), 3u);
        ASSERT_FALSE(soft.empty() || broad.empty() || fine.empty());
        EXPECT_NEAR(lostSlope[0], soft[0] * soft[0], 1e-3f);
        EXPECT_NEAR(lostSlope[1], broad[0] * broad[0], 1e-3f);
        EXPECT_NEAR(lostSlope[2], fine[0] * fine[0], 1e-3f);

        // The glints' lobe with the shader's own numbers, on level snow 15 m in front of an eye that
        // drifts sideways at a metre a second, towards a sun 12 degrees up.
        const std::string layer = readShader("include/SnowLayer.glsl");
        EXPECT_NE(layer.find("vec2 scaled = absWorldPos.xz / exp2(first + float(i));"), std::string::npos)
            << "level snow cuts cubes at one height: whole stretches would hold no crystal";
        const auto lobe = numbersAfter(layer, "float lit = smoothstep(");
        ASSERT_EQ(lobe.size(), 3u);
        const glm::vec3 sun = glm::normalize(glm::vec3(0.0f, std::tan(glm::radians(12.0f)), 1.0f));
        std::mt19937 random(2204);
        const auto uniform = [&random]()
        {
            return static_cast<f32>(random()) / 2147483648.0f - 1.0f; // [-1, 1)
        };
        u32 lit = 0;
        u32 lost = 0;
        constexpr u32 kCrystals = 200'000;
        for (u32 crystal = 0; crystal < kCrystals; ++crystal)
        {
            const glm::vec3 facing(uniform(), uniform(), uniform());
            const glm::vec3 mirror = glm::normalize(glm::vec3(0.0f, 1.0f, 0.0f) + lobe[2] * facing * glm::abs(facing));
            const auto seen = [&](f32 aside)
            {
                const glm::vec3 view = glm::normalize(glm::vec3(aside, 5.5f, -14.0f));
                const f32 shine = glm::smoothstep(lobe[0], lobe[1], glm::dot(mirror, glm::normalize(view + sun)));
                return shine * shine;
            };
            if (seen(0.0f) < 0.5f)
                continue;
            ++lit;
            lost += seen(1.0f / 6.0f) < 0.1f; // ten frames on
        }
        EXPECT_GT(lit, kCrystals / 200) << "no glitter";
        EXPECT_LT(lit, kCrystals / 6) << "a sheet of light, not points";
        EXPECT_LT(lost, lit / 50) << lost << " of " << lit << " glints were gone within ten frames: they flash";
    }
} // namespace Kestrel::Tests
