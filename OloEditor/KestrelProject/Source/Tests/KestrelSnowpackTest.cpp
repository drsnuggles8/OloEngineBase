// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetPack.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameWorld.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Serialization/FileStream.h"
#include "OloEngine/Terrain/TerrainGenerator.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        void AdvanceSnow(Scene& scene, u64 target)
        {
            ASSERT_TRUE(scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
            for (u32 step = 0; step < 100 && Clock::Now(scene) < target; ++step)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), target);
        }

        void StartStorm(Scene& scene, u32 tick = 60)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(1737), "Mountain");
            terrain.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true, {} });
            terrain.AddComponent<TerrainComponent>();
            terrain.AddComponent<KestrelWeatherComponent>();
            scene.CreateEntity("Construction Site").AddComponent<KestrelConstructionComponent>().Parcel = 1737; // the quality map finds the pistes by it
            auto& clock = Clock::Ensure(scene);
            clock.TickSeconds = tick;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NE(Snow::Find(scene), nullptr);
            auto& day = Weather::Find(scene)->Today;
            day.Station = day.Summit = { -12.0f, 40.0f, 0.0f, 0.85f, 0.95f, 0, 0.0f };
            day.PrecipitationStartHour = 0;
            day.PrecipitationHours = 2;
        }
    } // namespace

    using KestrelSnowpack = KestrelSceneTest;

    TEST_F(KestrelSnowpack, BareGroundRendersBare)
    {
        // #1736 supplies two final material weight readbacks. White pixels
        // include lighting, atmosphere and overlays, so cannot prove this.
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld(BareJanuary());
        RunFrames(1, 0.0f);
        const auto* field = Snow::Find(*m_Scene);
        ASSERT_NE(field, nullptr);
        ASSERT_EQ(field->Grid.IntegratedMass(), 0);
        auto mountain = m_Scene->TryGetEntityWithUUID(UUID(173000000000003ull));
        ASSERT_TRUE(mountain);
        const auto& terrain = mountain->GetComponent<TerrainComponent>();
        ASSERT_TRUE(terrain.m_AutoMaterial);
        std::array<f32, MAX_TERRAIN_LAYERS> weights{};
        TerrainGenerator::EvaluateLayerWeights(0.9f, 20.0f, terrain.m_LayerRules, weights);
        ASSERT_GT(weights[2], 0.0f) << "The authored alpine snow rule is a counterexample to max(mask, depth).";

        const auto directory = Env::Get("OLO_KESTREL_COVER_MASKS");
        if (!directory)
            GTEST_SKIP() << "Set OLO_KESTREL_COVER_MASKS to the #1736 material readbacks for this backend and path";
        const auto read = [&](const char* name, std::vector<u8>& mask)
        {
            std::ifstream input(std::filesystem::path(*directory) / name, std::ios::binary);
            ASSERT_TRUE(input) << name;
            mask.resize(Snow::kResolution * Snow::kResolution);
            ASSERT_TRUE(input.read(reinterpret_cast<char*>(mask.data()), static_cast<std::streamsize>(mask.size())));
            ASSERT_EQ(input.peek(), std::char_traits<char>::eof());
        };
        std::vector<u8> bare;
        std::vector<u8> covered;
        ASSERT_NO_FATAL_FAILURE(read("start.r8", bare));
        ASSERT_NO_FATAL_FAILURE(read("noon.r8", covered));
        EXPECT_EQ(std::count_if(bare.begin(), bare.end(), [](u8 weight)
                                { return weight > 0; }),
                  0);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 12 * 3600));
        ASSERT_GT(field->Grid.IntegratedMass(), 0);
        i32 visible = 0;
        i32 leaks = 0;
        for (i32 z = 0; z < Snow::kResolution; ++z)
            for (i32 x = 0; x < Snow::kResolution; ++x)
                if (covered[z * Snow::kResolution + x] > 0)
                {
                    ++visible;
                    leaks += field->Grid[field->Grid.Index(x, z)].Snow.DepthMm() == 0;
                }
        EXPECT_GT(visible, 0) << "The positive control must draw snow";
        EXPECT_EQ(leaks, 0);
    }

    TEST_F(KestrelSnowpack, LooseAndCookedStartScenesHaveBothControlsAndTheSameFirstSnow)
    {
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        const SceneAssetSerializer cooker;
        const auto path = FreshTempDir("SnowpackCookedStart") / "start.bin";
        AssetSerializationInfo written{};
        {
            FileStreamWriter writer(path);
            ASSERT_TRUE(writer.IsStreamGood());
            ASSERT_TRUE(cooker.SerializeToAssetPack(m_Scene, writer, written));
            ASSERT_TRUE(writer.IsStreamGood());
        }
        FileStreamReader reader(path);
        AssetPackFile::SceneInfo info{};
        info.Handle = static_cast<AssetHandle>(1737u);
        info.PackedOffset = written.Offset;
        info.PackedSize = written.Size;
        auto cooked = cooker.DeserializeSceneFromAssetPack(reader, info);
        ASSERT_TRUE(cooked);
        for (auto scene : { m_Scene, cooked })
        {
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            auto depth = scene->TryGetEntityWithUUID(UUID(173700000000001ull));
            auto quality = scene->TryGetEntityWithUUID(UUID(173700000000003ull));
            ASSERT_TRUE(depth && quality);
            EXPECT_EQ(depth->GetName(), "Dock Depth");
            EXPECT_EQ(quality->GetName(), "Dock Quality");
            scene->PrepareNewGameWorld(BareJanuary());
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto* lifts = Lifts::Find(*scene);
            ASSERT_NE(lifts, nullptr);
            EXPECT_EQ(lifts->Staffing, Lifts::StaffingPolicy::Required);
            EXPECT_EQ(lifts->OperatorLimit, Lifts::kMaxLifts);
            EXPECT_EQ(lifts->Roster.Hired, 0u);
            EXPECT_EQ(lifts->Roster.HourlyWage, 500);
            EXPECT_EQ(lifts->UnpostedWages, 0);
            ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*scene, 12 * 3600));
            const auto* field = Snow::Find(*scene);
            ASSERT_NE(field, nullptr);
            EXPECT_GT(field->Grid.IntegratedMass(), 0);
        }
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*cooked));
    }

    TEST_F(KestrelSnowpack, SliceCompassAndGradientMeltTheSouthFacingSlopeFirst)
    {
        Climate::RegionalNormals normals;
        normals.Valley.AltitudeMetres = 766.0f;
        normals.Summit.AltitudeMetres = 1964.0f;
        Climate::Day clear;
        clear.Station.TemperatureC = clear.Summit.TemperatureC = 4.0f;
        Snowpack::Column south{ .Old = 74'000 };
        auto north = south;
        for (i32 day = 80; day < 87; ++day)
        {
            for (u32 hour = 0; hour < 24; ++hour)
            {
                const auto sun = Climate::PrepareHour(hour, { .DayOfYear = day, .LatitudeDegrees = 47.36f, .NorthOffsetDegrees = 180.0f, .MirrorAzimuth = true });
                const auto forcing = [&](f32 grade)
                {
                    return Snow::ForcingOf(Climate::SampleHour(clear, sun, normals, 2, 1400.0f, { { 0.0f, grade } }, {}), 1400.0f);
                };
                Snowpack::AdvanceHour(south, forcing(0.8f), Snow::kAlpine);
                Snowpack::AdvanceHour(north, forcing(-0.8f), Snow::kAlpine);
            }
        }
        EXPECT_EQ(south.Mass(), 0);
        EXPECT_GT(north.DepthMm(), 0);
    }

    TEST_F(KestrelSnowpack, ProposedGaugeAdjustmentAppliesOnlyToSolidWater)
    {
        Climate::Hour storm;
        storm.Weather.PrecipitationMm = 10.0f;
        storm.Weather.TemperatureC = -5.0f;
        EXPECT_EQ(Snow::ForcingOf(storm, 800.0f).Snow, 10'000);
        EXPECT_EQ(Snow::ForcingOf(storm, 2000.0f).Snow, 13'000);
        EXPECT_EQ(Snow::ForcingOf(storm, 3000.0f).Snow, 15'000);
        storm.Weather.TemperatureC = 3.0f;
        EXPECT_EQ(Snow::ForcingOf(storm, 3000.0f).Rain, 10'000);
        EXPECT_EQ(Snow::ForcingOf(storm, 3000.0f).Snow, 0);
    }

    TEST_F(KestrelSnowpack, OnlyCompletedHoursAdvanceEvenWhenTheClockTickStraddlesAnHour)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene, 2700));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 2700));
        const auto* field = Snow::Find(*m_Scene);
        ASSERT_NE(field, nullptr);
        EXPECT_EQ(field->Grid.IntegratedMass(), 0);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 5400));
        EXPECT_EQ(field->Grid[0].Snow.Mass(), 20'000);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 8100));
        EXPECT_EQ(field->Grid[0].Snow.Mass(), 40'000);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, kSecondsPerDay));
        EXPECT_EQ(field->Grid[0].Snow.DryHours, 22);
        EXPECT_EQ(Weather::Find(*m_Scene)->DayStart, kSecondsPerDay);
    }

    TEST_F(KestrelSnowpack, RainSpoilsPowderAndColdLeavesIce)
    {
        Snowpack::Column snow;
        EXPECT_EQ(Snow::Classify(snow, 0), Snow::Quality::Bare);
        Snowpack::AdvanceHour(snow, { .Snow = 60'000, .Air = -20 });
        EXPECT_EQ(Snow::Classify(snow, 0), Snow::Quality::Powder);
        Snowpack::AdvanceHour(snow, { .Rain = 500, .Air = 30 });
        EXPECT_EQ(Snow::Classify(snow, 0), Snow::Quality::Wet);
        Snowpack::AdvanceHour(snow, { .Rain = 20'000, .Air = 30 });
        EXPECT_EQ(Snow::Classify(snow, 0), Snow::Quality::Slush);
        for (i32 i = 0; i < 4; ++i)
            Snowpack::AdvanceHour(snow, { .Air = -120 });
        EXPECT_EQ(Snow::Classify(snow, 0), Snow::Quality::Ice);
    }

    TEST_F(KestrelSnowpack, BareTrafficDoesNotSpendSlotsAndScrapingLeavesThePackedBase)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        const auto before = StateDigest::Compute(*m_Scene);
        ASSERT_FALSE(Snow::RecordTraffic(*m_Scene, { 8, 8, 120, 10, 1 }));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        EXPECT_EQ(Snow::Find(*m_Scene)->Splits.Num(), 0);

        for (const i32 water : { 0, 40 })
        {
            Snow::Field field;
            ASSERT_TRUE(field.Refine(0));
            field.Grid[0].Snow = { .Fresh = Snow::kPackedBase + 1000, .Liquid = water, .Temperature = water ? 0 : -35, .DryHours = 2 };
            const auto mass = field.Grid.IntegratedMass();
            ASSERT_TRUE(Snow::RecordTraffic(field, { 0, 0, 120, 10, 1 }));
            EXPECT_EQ(field.Grid[0].Snow.Fresh + field.Grid[0].Snow.Old, Snow::kPackedBase);
            EXPECT_EQ(field.Grid[field.Grid.Index(1, 0)].Snow.Fresh + field.Grid[field.Grid.Index(1, 0)].Snow.Old, 1000);
            EXPECT_EQ(field.Grid.IntegratedMass(), mass);
            const auto worn = field.Grid[0].Snow;
            ASSERT_TRUE(Snow::RecordTraffic(field, { 0, 0, 120, 10, 1 }));
            EXPECT_EQ(field.Grid[0].Snow.Mass(), worn.Mass()) << "more skiers take nothing more";
            EXPECT_GT(field.Wear[0], 0);
        }
    }

    TEST_F(KestrelSnowpack, TrafficBeyondTheOriginal384TilesKeepsUntouchedLanesPristine)
    {
        Snow::Field field;
        const Snowpack::Column initial{ .Fresh = 20'000, .Old = 60'000, .OldDensity = 320 };
        for (auto& cell : field.Grid.Cells())
            cell.Snow = initial;
        const auto mass = field.Grid.IntegratedMass();
        const auto pass = [](i32 tile)
        {
            return Snow::Traffic{ tile % Snow::kTiles * Snowpack::Grid::kSide + 1,
                                  tile / Snow::kTiles * Snowpack::Grid::kSide + 1, 15, 25, 1 };
        };
        for (i32 tile = 0; tile < 384; ++tile)
            ASSERT_TRUE(Snow::RecordTraffic(field, pass(tile)));
        for (const i32 tile : { 384, 385 })
        {
            auto tested = field;
            const auto skier = pass(tile);
            const auto neighbour = pass(tile == 384 ? 385 : 384);
            ASSERT_TRUE(Snow::RecordTraffic(tested, skier));
            const auto lane = tested.Grid.Index(skier.X, skier.Z);
            EXPECT_EQ(tested.Wear[lane], 30);
            EXPECT_LT(tested.Grid[lane].Snow.DepthMm(), initial.DepthMm());
            for (const auto control : { tested.Grid.Index(skier.X + 2, skier.Z), tested.Grid.Index(neighbour.X, neighbour.Z) })
            {
                EXPECT_EQ(tested.Wear[control], 0);
                EXPECT_EQ(tested.Grid[control].Snow, initial);
            }
            EXPECT_EQ(tested.Grid.IntegratedMass(), mass);
        }
    }

    TEST_F(KestrelSnowpack, ScrapingAtTheBoundaryChangesOnlyTheBankLane)
    {
        Snow::Field field;
        for (auto& cell : field.Grid.Cells())
            cell.Snow = { .Fresh = 20'000, .Old = Snow::kPackedBase };
        const auto initial = field.Grid[1].Snow;
        const auto mass = field.Grid.IntegratedMass();
        auto reversed = field;
        ASSERT_TRUE(reversed.Refine(1));
        for (auto* mountain : { &field, &reversed })
        {
            ASSERT_TRUE(Snow::RecordTraffic(*mountain, { 3, 0, 120, 10, 1 }));
            const auto& grid = mountain->Grid;
            EXPECT_GT(grid[grid.Index(4, 0)].Snow.Mass(), initial.Mass());
            EXPECT_EQ(grid[grid.Index(5, 0)].Snow, initial);
            EXPECT_EQ(grid[grid.Index(4, 1)].Snow, initial);
            EXPECT_EQ(grid.IntegratedMass(), mass);
        }
        EXPECT_EQ(field.Grid[field.Grid.Index(4, 0)].Snow, reversed.Grid[reversed.Grid.Index(4, 0)].Snow);
    }

    TEST_F(KestrelSnowpack, SameDayMapAndWeatherEditsInvalidateTheLocalCache)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        auto entity = m_Scene->TryGetEntityWithUUID(UUID(1737));
        ASSERT_TRUE(entity);
        auto& reference = entity->GetComponent<KestrelGeoReferenceComponent>();
        reference.BaseElevationMetres = 2317.0f;
        reference.NorthOffsetDegrees = 90.0f;
        auto& weather = *Weather::Find(*m_Scene);
        weather.Today.Summit.PrecipitationMm = 60.0f;
        const auto high = Weather::AtHour(*m_Scene, { 0, 0, 0 }, 1);
        ASSERT_TRUE(high);
        EXPECT_NEAR(high->Weather.PrecipitationMm, 30.0f * Weather::PrecipitationScale(2317, 1964), 0.001f);
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto cold = Scene::Create();
        cold->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*cold, saved));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 7200));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*cold, 7200));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*cold));
        EXPECT_GT(Snow::Find(*m_Scene)->Grid[0].Snow.Mass(), 80'000);
    }

    TEST_F(KestrelSnowpack, SectorWindExpiresAt24And72HoursAndDrainageSurvivesRefinementAndReload)
    {
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld(BareJanuary());
        RunFrames(1, 0.0f);
        auto* weather = Weather::Find(*m_Scene);
        ASSERT_TRUE(weather && weather->Microclimate);
        auto& day = weather->Today;
        day.Station = day.Summit = { -15.0f, 60.0f, 14.0f, 0.8f, 0.9f, 2, 20.0f };
        day.PrecipitationStartHour = 0;
        day.PrecipitationHours = 1;
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        auto& field = Simulation::WorldEntity(*m_Scene).GetComponent<KestrelSnowpackComponent>().Mountain;
        u64 incoming = 0;
        u64 outgoing = 0;
        i32 lee = -1;
        for (i32 sector = 0; sector < Snow::kSectors; ++sector)
        {
            const auto flow = field.RecentWind(sector, 24);
            incoming += flow.Incoming;
            outgoing += flow.Outgoing;
            if (flow.Incoming > flow.Outgoing)
                lee = sector;
        }
        ASSERT_GT(incoming, 0u);
        EXPECT_EQ(incoming, outgoing);
        ASSERT_GE(lee, 0);
        const auto loaded = field.RecentWind(lee, 1).Incoming;
        day.Station = day.Summit = { 12.0f, 40.0f, 0.0f, 0.8f, 0.9f, 2, 0.0f };
        day.PrecipitationStartHour = 1;
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 7200));
        const auto drainage = field.Drained(lee);
        ASSERT_GT(drainage, 0u);
        ASSERT_TRUE(field.Refine(lee));
        EXPECT_EQ(field.Drained(lee), drainage);
        EXPECT_EQ(field.RecentWind(lee, 72).Incoming, loaded);

        const auto digest = StateDigest::Compute(*m_Scene);
        const auto bytes = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ++field.Drainage[lee];
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest);
        --field.Drainage[lee];
        ++field.WindHistory[lee].Incoming;
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest);
        --field.WindHistory[lee].Incoming;

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, bytes));
        ASSERT_EQ(StateDigest::Compute(*restored), digest);
        auto& other = Simulation::WorldEntity(*restored).GetComponent<KestrelSnowpackComponent>().Mountain;
        EXPECT_EQ(other.Drained(lee), drainage);
        EXPECT_EQ(other.RecentWind(lee, 72).Incoming, loaded);
        // Keep the following hours calm, isolating expiration from new storms.
        const auto geo = GeoReference::Find(*restored);
        ASSERT_TRUE(geo);
        auto calm = *Weather::Find(*restored);
        calm.Today.Station.PrecipitationMm = calm.Today.Summit.PrecipitationMm = 0.0f;
        for (u32 h = 2; h < 73; ++h)
        {
            Snow::Step(other, calm, *geo, Calendar::DateOf(h * 3600, {}), h % 24);
            EXPECT_EQ(other.RecentWind(lee, 24).Incoming, h < 24 ? loaded : 0u);
            EXPECT_EQ(other.RecentWind(lee, 72).Incoming, h < 72 ? loaded : 0u);
        }
        EXPECT_GE(other.Drained(lee), drainage);
        EXPECT_EQ(other.Hours, 73u);
        EXPECT_EQ(other.WindHistory.Num(), Snow::kSectors * Snow::kHistoryHours);
    }

    TEST_F(KestrelSnowpack, TrafficPacksAndScrapesLocallyWithNoMassLoss)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        CoverWithSnow(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        const auto* field = Snow::Find(*m_Scene);
        ASSERT_NE(field, nullptr);
        const auto& grid = field->Grid;
        const auto before = StateDigest::Compute(*m_Scene);
        const i64 mass = grid.IntegratedMass();
        const auto untouched = grid[0].Snow;
        EXPECT_FALSE(Snow::RecordTraffic(*m_Scene, { -1, 0, 50, 20, 1 }));
        EXPECT_FALSE(Snow::RecordTraffic(*m_Scene, { 0, 0, 50, 0, 1 }));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 0, 0, 50, 20, 1 }));
        const auto at = grid.Index(0, 0);
        EXPECT_EQ(Snow::Classify(grid[at].Snow, field->Wear[at]), Snow::Quality::Packed);
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 0, 0, 50, 20, 1 }));
        EXPECT_EQ(Snow::Classify(grid[at].Snow, field->Wear[at]), Snow::Quality::Crud);
        EXPECT_LT(grid[at].Snow.DepthMm(), untouched.DepthMm());
        EXPECT_GT(grid[grid.Index(1, 0)].Snow.Mass(), untouched.Mass());
        EXPECT_EQ(grid[grid.Index(2, 0)].Snow, untouched);
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 3, 0, 50, 40, 1 }));
        EXPECT_LT(field->Wear[grid.Index(3, 0)], field->Wear[at]);
        EXPECT_EQ(grid.IntegratedMass(), mass);
        EXPECT_NE(StateDigest::Compute(*m_Scene), before);
    }

    TEST_F(KestrelSnowpack, MapAndCameraAreReadOnlyAndTheLegendFollowsTheField)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        const auto revision = Overlays::Revision(*m_Scene, Overlays::Kind::SnowDepth);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        EXPECT_NE(Overlays::Revision(*m_Scene, Overlays::Kind::SnowDepth), revision);
        const auto quality = Overlays::Revision(*m_Scene, Overlays::Kind::SnowQuality);
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 0, 0, 120, 20, 1 }));
        EXPECT_NE(Overlays::Revision(*m_Scene, Overlays::Kind::SnowQuality), quality);
        const auto before = StateDigest::Compute(*m_Scene);
        auto camera = m_Scene->CreateEntity("Observer");
        camera.AddComponent<CameraComponent>().Primary = true;
        for (const auto kind : { Overlays::Kind::SnowDepth, Overlays::Kind::SnowQuality })
        {
            camera.GetComponent<TransformComponent>().Translation += glm::vec3(500.0f, 1200.0f, 0.0f);
            RunFrames(1, 0.0f);
            Overlays::Description description;
            TerrainOverlayField map;
            u64 id = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(*m_Scene, kind, description, reason)) << reason;
            ASSERT_TRUE(Overlays::BuildField(*m_Scene, kind, map, id, reason)) << reason;
            EXPECT_EQ(id, 1737u);
            EXPECT_TRUE(map.IsValid());
            const bool depth = kind == Overlays::Kind::SnowDepth;
            std::set<TerrainOverlayPattern> patterns;
            for (const auto& entry : description.Legend.Classes)
                EXPECT_TRUE(patterns.insert(entry.Pattern).second);
            EXPECT_EQ(patterns.size(), depth ? 7u : static_cast<sizet>(Overlays::Need::Count));
            // The quality map colours what people ride on, and here is no piste (KestrelSnowWhereRidden).
            EXPECT_EQ(map.At(0, 0), depth ? 1 : kTerrainOverlayNoData);
            EXPECT_EQ(map.At(2, 0), depth ? 2 : kTerrainOverlayNoData);
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        }
    }

    TEST_F(KestrelSnowpack, PausedMapsTrackTerrainRemovalAndRestoration)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(1737));
        ASSERT_TRUE(terrain);
        for (const auto kind : { Overlays::Kind::SnowDepth, Overlays::Kind::SnowQuality })
        {
            TerrainOverlayField map;
            u64 id = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::BuildField(*m_Scene, kind, map, id, reason)) << reason;
            const auto initial = Overlays::Revision(*m_Scene, kind);
            terrain->RemoveComponent<TerrainComponent>();
            const auto absent = Overlays::Revision(*m_Scene, kind);
            EXPECT_NE(initial, absent);
            EXPECT_FALSE(Overlays::BuildField(*m_Scene, kind, map, id, reason));
            EXPECT_FALSE(reason.empty());
            terrain->AddComponent<TerrainComponent>();
            EXPECT_NE(Overlays::Revision(*m_Scene, kind), absent);
            EXPECT_TRUE(Overlays::BuildField(*m_Scene, kind, map, id, reason)) << reason;
            EXPECT_EQ(id, 1737u);
        }
    }

    TEST_F(KestrelSnowpack, SaveResumesWithTheSameRefinementWaterWearAndDigest)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
        CoverWithSnow(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 25, 16, 300, 30, -1 }));
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 5, 6, 90, 30, 1 }));
        CanonicalHasher hash;
        hash.BeginSection(Snow::kChannel);
        Snow::Digest(*m_Scene, hash);
        EXPECT_EQ(hash.Finish(), 934130287299808960ull);
        RecordProperty("snow_digest", std::to_string(hash.Finish()));
        const auto bytes = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(bytes.empty());
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*other, bytes));
        ASSERT_NE(Snow::Find(*other), nullptr);
        EXPECT_EQ(StateDigest::Compute(*other), StateDigest::Compute(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, kSecondsPerDay + 3600));
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*other, kSecondsPerDay + 3600));
        EXPECT_EQ(StateDigest::Compute(*other), StateDigest::Compute(*m_Scene));
        auto& changed = Simulation::WorldEntity(*other).GetComponent<KestrelSnowpackComponent>().Mountain;
        changed.Wear[0] += 1;
        EXPECT_NE(StateDigest::Compute(*other), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelSnowpack, FluxRingRoundTripPreservesTheCursorAndRejectsUnbalancedTransport)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelSnowpackComponent");
        ASSERT_NE(info, nullptr);
        KestrelSnowpackComponent source;
        auto& field = source.Mountain;
        field.Hours = 73;
        field.Drainage[2] = 45'678;
        field.WindHistory.SetNum(Snow::kHistoryHours * Snow::kSectors);
        field.WindHistory[0].Incoming = 25;
        field.WindHistory[1].Outgoing = 25;
        field.WindHistory[Snow::kSectors].Incoming = 75;
        field.WindHistory[Snow::kSectors + 1].Outgoing = 75;
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, &source);
        ASSERT_FALSE(writer.IsError());

        KestrelSnowpackComponent target;
        FMemoryReader reader(bytes);
        info->SerializeSaveGame(reader, &target);
        ASSERT_FALSE(reader.IsError());
        EXPECT_EQ(target.Mountain.Drained(2), 45'678u);
        EXPECT_EQ(target.Mountain.RecentWind(0, 24).Incoming, 25u);
        EXPECT_EQ(target.Mountain.RecentWind(0, 72).Incoming, 100u);
        EXPECT_EQ(target.Mountain.RecentWind(1, 72).Outgoing, 100u);

        // A plausible per-sector value still violates the whole-hour balance.
        const u32 extra = 1;
        ASSERT_GT(bytes.size(), sizeof(extra));
        std::memcpy(bytes.data() + bytes.size() - sizeof(extra), &extra, sizeof(extra));
        FMemoryReader invalid(bytes);
        target.Mountain.Drainage[2] = 99;
        info->SerializeSaveGame(invalid, &target);
        EXPECT_TRUE(invalid.IsError());
        EXPECT_EQ(target.Mountain.Drained(2), 99u);
    }

    TEST_F(KestrelSnowpack, RestoringAUsedBlockDropsOldCellsAndRejectsBadDataAtomically)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelSnowpackComponent");
        ASSERT_NE(info, nullptr);
        KestrelSnowpackComponent source;
        ASSERT_TRUE(source.Mountain.Refine(5));
        for (i32 tile = 6; tile < 391; ++tile)
            ASSERT_TRUE(source.Mountain.Refine(tile));
        source.Mountain.Grid[5].Snow = { 12'350, 4650, 100, 502, 140, 370, 0, 24 };
        source.Mountain.Wear[5] = 123;
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, &source);
        ASSERT_FALSE(writer.IsError());

        KestrelSnowpackComponent target;
        ASSERT_TRUE(target.Mountain.Refine(1));
        ASSERT_TRUE(target.Mountain.Refine(5));
        FMemoryReader reader(bytes);
        info->SerializeSaveGame(reader, &target);
        ASSERT_FALSE(reader.IsError());
        ASSERT_EQ(target.Mountain.Grid.Size(), source.Mountain.Grid.Size());
        EXPECT_FALSE(target.Mountain.Grid.Refined(1));
        EXPECT_TRUE(target.Mountain.Grid.Refined(390));
        EXPECT_EQ(target.Mountain.Grid[5].Snow, source.Mountain.Grid[5].Snow);
        EXPECT_EQ(target.Mountain.Wear[5], 123);
        const sizet start = 2 + static_cast<sizet>(source.Mountain.Splits.Num());
        const sizet operations = start + 9 * static_cast<sizet>(source.Mountain.Grid.Size());
        const sizet history = operations + 1; // empty operations list
        for (const sizet word : std::array<sizet, 9>{ 0, 1, 2, start, start + 4, start + 8, operations, history + 1, history + 2 })
        {
            SCOPED_TRACE(word);
            auto bad = bytes;
            const i32 invalid = -1;
            ASSERT_GE(bad.size(), (word + 1) * sizeof(i32));
            std::memcpy(bad.data() + word * sizeof(i32), &invalid, sizeof(i32));
            FMemoryReader broken(bad);
            info->SerializeSaveGame(broken, &target);
            EXPECT_TRUE(broken.IsError());
            EXPECT_EQ(target.Mountain.Grid[5].Snow, source.Mountain.Grid[5].Snow);
        }
    }
} // namespace Kestrel::Tests
