// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetPack.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameWorld.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Serialization/FileStream.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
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
            scene->PrepareNewGameWorld({});
            scene->OnUpdateRuntime(Timestep{ 0.0f });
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

    TEST_F(KestrelSnowpack, BareTrafficDoesNotSpendSlotsAndScrapingClearsTheLastSnow)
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
            field.Grid[0].Snow = { .Fresh = 1000, .Liquid = water, .Temperature = water ? 0 : -35, .DryHours = 2 };
            const auto mass = field.Grid.IntegratedMass();
            ASSERT_TRUE(Snow::RecordTraffic(field, { 0, 0, 120, 10, 1 }));
            EXPECT_EQ(field.Grid[0].Snow, Snowpack::Column{});
            EXPECT_EQ(field.Wear[0], 0);
            EXPECT_EQ(field.Grid[field.Grid.Index(1, 0)].Snow.Liquid, water);
            EXPECT_EQ(field.Grid.IntegratedMass(), mass);
        }
    }

    TEST_F(KestrelSnowpack, TrafficPacksAndScrapesLocallyWithNoMassLoss)
    {
        ASSERT_NO_FATAL_FAILURE(StartStorm(*m_Scene));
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
            EXPECT_EQ(map.Width, Snow::kResolution);
            std::set<TerrainOverlayPattern> patterns;
            for (const auto& entry : description.Legend.Classes)
                EXPECT_TRUE(patterns.insert(entry.Pattern).second);
            EXPECT_EQ(patterns.size(), 7u);
            EXPECT_EQ(map.At(0, 0), kind == Overlays::Kind::SnowDepth ? 1 : static_cast<u8>(Snow::Quality::Crud));
            EXPECT_EQ(map.At(2, 0), kind == Overlays::Kind::SnowDepth ? 2 : static_cast<u8>(Snow::Quality::Powder));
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
        ASSERT_NO_FATAL_FAILURE(AdvanceSnow(*m_Scene, 3600));
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 25, 16, 300, 30, -1 }));
        ASSERT_TRUE(Snow::RecordTraffic(*m_Scene, { 5, 6, 90, 30, 1 }));
        CanonicalHasher hash;
        hash.BeginSection(Snow::kChannel);
        Snow::Digest(*m_Scene, hash);
        EXPECT_EQ(hash.Finish(), 1267061593684839842ull);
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

    TEST_F(KestrelSnowpack, RestoringAUsedBlockDropsOldCellsAndRejectsBadDataAtomically)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelSnowpackComponent");
        ASSERT_NE(info, nullptr);
        KestrelSnowpackComponent source;
        ASSERT_TRUE(source.Mountain.Refine(5));
        source.Mountain.Grid[5].Snow = { 12'350, 4650, 100, 502, 140, 370, 0, 24 };
        source.Mountain.Wear[5] = 123;
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, &source);
        ASSERT_FALSE(writer.IsError());

        KestrelSnowpackComponent target;
        ASSERT_TRUE(target.Mountain.Refine(7));
        ASSERT_TRUE(target.Mountain.Refine(5));
        FMemoryReader reader(bytes);
        info->SerializeSaveGame(reader, &target);
        ASSERT_FALSE(reader.IsError());
        ASSERT_EQ(target.Mountain.Grid.Size(), source.Mountain.Grid.Size());
        EXPECT_FALSE(target.Mountain.Grid.Refined(7));
        EXPECT_EQ(target.Mountain.Grid[5].Snow, source.Mountain.Grid[5].Snow);
        EXPECT_EQ(target.Mountain.Wear[5], 123);
        for (const sizet word : { 0u, 1u, 2u, 3u, 7u, 11u })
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
