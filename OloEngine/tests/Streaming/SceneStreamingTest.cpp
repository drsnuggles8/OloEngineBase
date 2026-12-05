#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Scene/Streaming/StreamingSettings.h"
#include "OloEngine/Scene/Streaming/StreamingRegion.h"
#include "OloEngine/Scene/Streaming/StreamingVolumeComponent.h"
#include "OloEngine/Scene/Streaming/StreamingRegionSerializer.h"
#include "OloEngine/Scene/Streaming/SceneStreamer.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/Scheduler.h"

#include "GameModule/GameModuleTestModule.h"

#include <glm/glm.hpp>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <thread>

using namespace OloEngine;

// ============================================================
// StreamingSettings Tests
// ============================================================

TEST(StreamingSettings, DefaultValues)
{
    StreamingSettings ss;

    EXPECT_FALSE(ss.Enabled);
    EXPECT_GT(ss.DefaultLoadRadius, 0.0f);
    EXPECT_GT(ss.DefaultUnloadRadius, ss.DefaultLoadRadius);
    EXPECT_GT(ss.MaxLoadedRegions, 0u);
    EXPECT_TRUE(ss.RegionDirectory.empty());
}

TEST(StreamingSettings, HysteresisGuarantee)
{
    StreamingSettings ss;
    EXPECT_GT(ss.DefaultUnloadRadius, ss.DefaultLoadRadius)
        << "Unload radius must exceed load radius for hysteresis";
}

// ============================================================
// StreamingVolumeComponent Tests
// ============================================================

TEST(StreamingVolumeComponent, DefaultValues)
{
    StreamingVolumeComponent svc;

    EXPECT_EQ(svc.RegionAssetHandle, 0u);
    EXPECT_EQ(svc.ActivationMode, StreamingActivationMode::Proximity);
    EXPECT_GT(svc.LoadRadius, 0.0f);
    EXPECT_GT(svc.UnloadRadius, svc.LoadRadius);
    EXPECT_FALSE(svc.IsLoaded);
}

TEST(StreamingVolumeComponent, ManualMode)
{
    StreamingVolumeComponent svc;
    svc.ActivationMode = StreamingActivationMode::Manual;
    EXPECT_EQ(svc.ActivationMode, StreamingActivationMode::Manual);
}

// ============================================================
// StreamingRegion Tests
// ============================================================

TEST(StreamingRegion, DefaultState)
{
    StreamingRegion region;
    EXPECT_EQ(region.m_State, StreamingRegion::State::Unloaded);
    EXPECT_TRUE(region.m_EntityUUIDs.IsEmpty());
    EXPECT_TRUE(region.m_Name.IsEmpty());
}

TEST(StreamingRegion, StateTransitions)
{
    StreamingRegion region;

    region.m_State = StreamingRegion::State::Loading;
    EXPECT_EQ(region.m_State, StreamingRegion::State::Loading);

    region.m_State = StreamingRegion::State::Ready;
    EXPECT_EQ(region.m_State, StreamingRegion::State::Ready);

    region.m_State = StreamingRegion::State::Unloading;
    EXPECT_EQ(region.m_State, StreamingRegion::State::Unloading);

    region.m_State = StreamingRegion::State::Unloaded;
    EXPECT_EQ(region.m_State, StreamingRegion::State::Unloaded);
}

TEST(StreamingRegion, BoundsStorage)
{
    StreamingRegion region;
    region.m_BoundsMin = glm::vec3(-100.0f, 0.0f, -100.0f);
    region.m_BoundsMax = glm::vec3(100.0f, 50.0f, 100.0f);

    EXPECT_FLOAT_EQ(region.m_BoundsMin.x, -100.0f);
    EXPECT_FLOAT_EQ(region.m_BoundsMax.x, 100.0f);
    EXPECT_FLOAT_EQ(region.m_BoundsMax.y, 50.0f);
}

TEST(StreamingRegion, LRUFrameTracking)
{
    StreamingRegion region;
    EXPECT_EQ(region.m_LastUsedFrame, 0u);

    region.m_LastUsedFrame = 42;
    EXPECT_EQ(region.m_LastUsedFrame, 42u);
}

TEST(StreamingRegion, EntityUUIDs)
{
    StreamingRegion region;
    region.m_EntityUUIDs.Emplace(UUID(123));
    region.m_EntityUUIDs.Emplace(UUID(456));

    EXPECT_EQ(region.m_EntityUUIDs.Num(), 2u);
}

// ============================================================
// SceneStreamerConfig Tests
// ============================================================

TEST(SceneStreamerConfig, DefaultValues)
{
    SceneStreamerConfig cfg;

    EXPECT_GT(cfg.LoadRadius, 0.0f);
    EXPECT_GT(cfg.UnloadRadius, cfg.LoadRadius);
    EXPECT_GT(cfg.MaxLoadedRegions, 0u);
    EXPECT_TRUE(cfg.RegionDirectory.IsEmpty());
}

TEST(SceneStreamerConfig, CustomValues)
{
    SceneStreamerConfig cfg;
    cfg.LoadRadius = 500.0f;
    cfg.UnloadRadius = 600.0f;
    cfg.MaxLoadedRegions = 32;
    cfg.RegionDirectory = "regions/";

    EXPECT_FLOAT_EQ(cfg.LoadRadius, 500.0f);
    EXPECT_FLOAT_EQ(cfg.UnloadRadius, 600.0f);
    EXPECT_EQ(cfg.MaxLoadedRegions, 32u);
    EXPECT_EQ(cfg.RegionDirectory, "regions/");
}

// ============================================================
// StreamingRegionSerializer Tests
// ============================================================

TEST(StreamingRegionSerializer, ParseInvalidYAML)
{
    auto path = OloEngine::Tests::TempFile("olo_test_nonexistent.oloregion");
    auto result = StreamingRegionSerializer::ParseRegionFile(path);
    EXPECT_FALSE(result["Region"]);
}

TEST(RegionMetadata, DefaultValues)
{
    StreamingRegionSerializer::RegionMetadata meta;
    EXPECT_EQ(meta.RegionID, UUID(0));
    EXPECT_TRUE(meta.Name.empty());
}

// ============================================================
// SceneStreamer Tests (no scene context)
// ============================================================

TEST(SceneStreamer, DefaultConstruction)
{
    SceneStreamer streamer;
    EXPECT_EQ(streamer.GetLoadedRegionCount(), 0u);
    EXPECT_EQ(streamer.GetPendingLoadCount(), 0u);
}

TEST(SceneStreamer, InitWithoutScene)
{
    SceneStreamer streamer;
    SceneStreamerConfig cfg;
    cfg.RegionDirectory = "nonexistent/";
    // Should not crash when initialized with null scene
    streamer.Initialize(nullptr, cfg);
    streamer.Shutdown();
}

TEST(SceneStreamer, ConfigAccessors)
{
    SceneStreamer streamer;
    auto& cfg = streamer.GetConfig();
    cfg.LoadRadius = 300.0f;
    EXPECT_FLOAT_EQ(streamer.GetConfig().LoadRadius, 300.0f);

    const auto& constRef = static_cast<const SceneStreamer&>(streamer);
    EXPECT_FLOAT_EQ(constRef.GetConfig().LoadRadius, 300.0f);
}

class SceneStreamerAsyncTest : public ::testing::Test
{
  protected:
    static void SetUpTestSuite()
    {
        LowLevelTasks::FScheduler::Get().StartWorkers();
    }

    static void TearDownTestSuite()
    {
        LowLevelTasks::FScheduler::Get().StopWorkers();
    }
};

TEST_F(SceneStreamerAsyncTest, PendingLoadsSurviveGrowthAndOrderedRemoval)
{
    constexpr u32 regionCount = 48;
    const auto directory = OloEngine::Tests::TempDir("regions");
    for (u32 index = 0; index < regionCount; ++index)
    {
        std::ofstream file(directory / (std::to_string(index) + ".oloregion"));
        ASSERT_TRUE(file.good());
        file << "Region: region_" << index << "\nRegionID: " << index + 1 << "\nEntities: []\n";
    }

    Ref<Scene> scene = Scene::Create();
    scene->SetRenderingEnabled(false);
    scene->GetStreamingSettings().MaxLoadedRegions = regionCount;
    SceneStreamerConfig config;
    config.RegionDirectory = directory.string();
    config.MaxLoadedRegions = regionCount;
    SceneStreamer streamer;
    streamer.Initialize(scene.Raw(), config);
    ASSERT_EQ(streamer.GetRegions().size(), regionCount);
    for (u32 index = 0; index < regionCount; ++index)
    {
        streamer.LoadRegion(UUID{ index + 1 });
    }
    // Completed worker tasks remain pending until Update consumes them, so this
    // guarantees growth of the array containing the owning task/region handles.
    ASSERT_EQ(streamer.GetPendingLoadCount(), regionCount);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    u64 frame = 0;
    while (streamer.GetPendingLoadCount() != 0 && std::chrono::steady_clock::now() < deadline)
    {
        streamer.Update(glm::vec3{ 0.0f }, ++frame);
        std::this_thread::yield();
    }
    EXPECT_EQ(streamer.GetPendingLoadCount(), 0u);
    EXPECT_EQ(streamer.GetLoadedRegionCount(), regionCount);
    for (const auto& [id, region] : streamer.GetRegions())
    {
        EXPECT_EQ(region->m_Name.ToStdString(), "region_" + std::to_string(static_cast<u64>(id) - 1));
        EXPECT_TRUE(region->m_EntityUUIDs.IsEmpty());
    }
    streamer.Shutdown();
    EXPECT_TRUE(streamer.GetRegions().empty());
}

// A region written while a native game module is active records the module, and a
// streamer without that module leaves it unloaded instead of instantiating its
// entities with the module's components dropped (issue #1731).
TEST_F(SceneStreamerAsyncTest, ARegionSavedWithAGameModuleIsNotStreamedInWithoutIt)
{
    using namespace OloEngine::Tests;
    GameModuleHost::ScopedModuleForTesting module{ kTestGameModule, &RegisterTestGameModule };
    ASSERT_TRUE(module.IsInstalled());
    const auto directory = OloEngine::Tests::TempDir("module_regions");
    {
        Ref<Scene> source = Scene::Create();
        source->SetRenderingEnabled(false);
        Entity counter = source->CreateEntity("Counter");
        counter.AddComponent<GameModuleTestCounter>().Step = 2.0f;
        auto region = Ref<StreamingRegion>::Create();
        region->m_Name = "with_module";
        region->m_RegionID = UUID{ 7 };
        region->m_EntityUUIDs.Add(counter.GetUUID());
        StreamingRegionSerializer(source).Serialize(region, directory / "with_module.oloregion");
    }

    // `byVolume`: requested by a proximity volume around the activation point, as in
    // play, instead of LoadRegion. Returns the loaded-region count, the counters that
    // streamed in, and how many frames after the first completion asked for the
    // region again.
    const auto stream = [&directory](bool byVolume)
    {
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        if (byVolume)
        {
            Entity volume = scene->CreateEntity("Volume");
            auto& component = volume.AddComponent<StreamingVolumeComponent>();
            component.RegionAssetHandle = AssetHandle(7);
            component.LoadRadius = 100.0f;
            component.UnloadRadius = 150.0f;
        }
        SceneStreamerConfig config;
        config.RegionDirectory = directory.string();
        SceneStreamer streamer;
        streamer.Initialize(scene.Raw(), config);
        u64 frame = 0;
        if (byVolume)
            streamer.Update(glm::vec3{ 0.0f }, ++frame); // the volume requests the region
        else
            streamer.LoadRegion(UUID{ 7 });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (streamer.GetPendingLoadCount() != 0 && std::chrono::steady_clock::now() < deadline)
        {
            streamer.Update(glm::vec3{ 0.0f }, ++frame);
            std::this_thread::yield();
        }
        u32 reRequests = 0;
        for (int i = 0; i < 5; ++i)
        {
            streamer.Update(glm::vec3{ 0.0f }, ++frame);
            reRequests += streamer.GetPendingLoadCount() != 0 ? 1u : 0u;
        }
        const u32 loaded = streamer.GetLoadedRegionCount();
        sizet counters = 0;
        for ([[maybe_unused]] const auto entity : scene->GetAllEntitiesWith<GameModuleTestCounter>())
            ++counters;
        streamer.Shutdown();
        return std::tuple{ loaded, counters, reRequests };
    };

    const auto [loadedWith, countersWith, reRequestsWith] = stream(false);
    EXPECT_EQ(loadedWith, 1u);
    EXPECT_EQ(countersWith, 1u) << "the module component did not stream in with its module active";

    GameModuleHost::SetRequiredModule({});
    const auto [loadedWithout, countersWithout, reRequestsWithout] = stream(true);
    EXPECT_EQ(loadedWithout, 0u) << "a region saved with a game module was instantiated without it";
    EXPECT_EQ(countersWithout, 0u);
    // A refused region stays refused until the module changes: the volume that still
    // wants it must not have it read and refused again every frame.
    EXPECT_EQ(reRequestsWithout, 0u) << "the refused region was requested again";
}

// ============================================================
// Activation Mode Enum Tests
// ============================================================

TEST(StreamingActivationMode, EnumValues)
{
    EXPECT_EQ(static_cast<u8>(StreamingActivationMode::Proximity), 0u);
    EXPECT_EQ(static_cast<u8>(StreamingActivationMode::Manual), 1u);
}

// ============================================================
// Round-trip Serialization Tests
// ============================================================

TEST(StreamingRegionSerializer, MetadataRoundTrip)
{
    // Build a minimal .oloregion YAML in memory
    YAML::Emitter out;
    out << YAML::BeginMap;
    out << YAML::Key << "Region" << YAML::Value << "TestRegion";
    out << YAML::Key << "RegionID" << YAML::Value << static_cast<u64>(42);
    out << YAML::Key << "BoundsMin" << YAML::Value << YAML::Flow << YAML::BeginSeq << -10.0f << -5.0f << -20.0f << YAML::EndSeq;
    out << YAML::Key << "BoundsMax" << YAML::Value << YAML::Flow << YAML::BeginSeq << 10.0f << 50.0f << 20.0f << YAML::EndSeq;
    out << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq << YAML::EndSeq;
    out << YAML::EndMap;

    // Write to temp file
    auto tempPath = OloEngine::Tests::TempFile("test_region_roundtrip.oloregion");
    {
        std::ofstream fout(tempPath);
        ASSERT_TRUE(fout.good());
        fout << out.c_str();
    }

    // Read back and verify metadata
    auto data = StreamingRegionSerializer::ParseRegionFile(tempPath);
    ASSERT_TRUE(data["Region"]);

    auto meta = StreamingRegionSerializer::ReadMetadata(data);
    EXPECT_EQ(meta.Name, "TestRegion");
    EXPECT_EQ(static_cast<u64>(meta.RegionID), 42u);
    EXPECT_FLOAT_EQ(meta.BoundsMin.x, -10.0f);
    EXPECT_FLOAT_EQ(meta.BoundsMin.y, -5.0f);
    EXPECT_FLOAT_EQ(meta.BoundsMin.z, -20.0f);
    EXPECT_FLOAT_EQ(meta.BoundsMax.x, 10.0f);
    EXPECT_FLOAT_EQ(meta.BoundsMax.y, 50.0f);
    EXPECT_FLOAT_EQ(meta.BoundsMax.z, 20.0f);
    EXPECT_EQ(meta.EntityCount, 0u);

    // Cleanup
    std::filesystem::remove(tempPath);
}
