// OLO_TEST_LAYER: Functional
// The mountain's snow as the player sees it (#2165): what each kind of snow maps to, that the
// picture holds the simulated depth where the simulation has it, and that showing it changes nothing.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Network/KestrelTrailTool.h"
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

#include <gtest/gtest.h>
#include <stb_image/stb_image.h>

#include <array>
#include <cmath>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace ConstructionFixture;
        using namespace OloEngine;

        constexpr f32 kSide = 256.0f;
        constexpr f32 kCell = kSide / static_cast<f32>(Snow::kResolution);

        void StartValley(Scene& scene)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Mountain");
            terrain.AddComponent<TerrainComponent>().m_WorldSizeX = kSide;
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
        constexpr std::array<Spot, 5> spots{ { { 20, 20, 1'200 }, { 60, 44, 0 }, { 90, 90, 90 }, { 121, 30, 400 }, { 140, 141, 0 } } };
        // Snow everywhere in a gentle gradient, so a smooth read has something true to hit.
        for (i32 i = 0; i < field.Grid.Size(); ++i)
            field.Grid[i].Snow = { .Old = 60'000, .OldDensity = 250 };
        for (const Spot& spot : spots)
            for (i32 dz = -3; dz <= 3; ++dz)
                for (i32 dx = -3; dx <= 3; ++dx)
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
        EXPECT_GT(map->SampleState(Centre(64, 44)).DepthMetres, 0.1f) << "the bare spot must have snow next to it";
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
        for (i32 frame = 0; frame < 120; ++frame)
            WinterLook::Present(*m_Scene, 1.0f / 60.0f);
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

        const glm::vec2 heights = map->GetOutsideRange();
        scene.RebaseOrigin({ 100.0f, 25.0f, -60.0f });
        WinterLook::Present(scene, 1.0f / 60.0f);
        const glm::vec3 moved = scene.AbsoluteToRebased({ 40.0f, 0.0f, 60.0f });
        EXPECT_NEAR(map->SampleRun({ moved.x, moved.z }).Edge, 3.0f, 0.1f);
        ASSERT_GT(std::abs(moved.y), 1.0f);
        EXPECT_NEAR(map->GetOutsideRange().x, heights.x + moved.y, 0.01f) << "the horizon's snow line stayed behind";
        EXPECT_NEAR(map->GetOutsideRange().y, heights.y + moved.y, 0.01f);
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
} // namespace Kestrel::Tests
