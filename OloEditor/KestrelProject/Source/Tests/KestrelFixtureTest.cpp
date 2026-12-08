#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional

#include "KestrelTestSupport.h"

#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kSeed = 42;
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }

        Ref<Scene> Prepare(const Json& configuration)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            GameModuleHost::GetActive()->GetFixtureHooks().Prepare(*scene, LoadDocument("cp0-probes.json"), configuration.at("data"), kSeed);
            return scene;
        }

        // Feed the editor's fixed-timestep accumulator two half frames per
        // step. The server calls the single-step entry directly.
        void RunEditorSteps(Scene& scene, u32 steps)
        {
            for (u32 frame = 0; frame < 2 * steps; ++frame)
                scene.OnUpdateRuntimeFixed(Timestep{ kFixedStep * 0.5f }, kFixedStep);
        }

        void CheckWork(const Scene& scene, u32 population, u32 steps)
        {
            const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
            const auto work = hooks.ReadWork(scene);
            EXPECT_EQ(scene.GetSimulationTick(), steps);
            EXPECT_EQ(work.SimulationTicks, steps);
            EXPECT_EQ(work.SimulatedSeconds, 60ull * steps);
            ASSERT_TRUE(work.EventsDelivered);
            EXPECT_GE(*work.EventsDelivered, 1u);
            Json metrics = Json::object();
            Json invariants = Json::object();
            hooks.Inspect(scene, metrics, invariants);
            EXPECT_EQ(metrics.at("probe_count"), population);
            EXPECT_EQ(metrics.at("probe_updates"), static_cast<u64>(population) * steps);
            EXPECT_EQ(metrics.at("ledger_postings"), 1u);
            for (const auto* name : { "ledger_balanced", "clock_delivery", "probe_steps" })
            {
                ASSERT_TRUE(invariants.contains(name)) << name;
                EXPECT_EQ(invariants.at(name), Json(true)) << name;
            }
        }
    } // namespace

    TEST(KestrelFixture, EditorFixedStepDigest)
    {
        const auto batch = LoadDocument("cp0-batch.json");
        const auto& baseline = batch.at("configurations").at(0);
        const u32 steps = baseline.at("engine_steps").get<u32>();
        auto scene = Prepare(baseline);
        RunEditorSteps(*scene, steps);
        CheckWork(*scene, 16, steps);
        RecordProperty("fixture_digest", StateDigest::Compute(*scene).ToString());
    }

    TEST(KestrelFixture, PisteNetworkFixtureRunsBothQueryWorkloads)
    {
        const auto batch = LoadDocument("cp0-piste-network-ladder.json");
        auto configuration = batch.at("configurations").at(0);
        configuration["data"]["population"] = 16u;
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        hooks.Prepare(*scene, LoadDocument("cp0-piste-network.json"), configuration.at("data"), kSeed);
        RunEditorSteps(*scene, 1);
        Json metrics = Json::object();
        Json invariants = Json::object();
        hooks.Inspect(*scene, metrics, invariants);
        EXPECT_EQ(invariants.at("piste_paths_agree"), true);
        const auto& network = metrics.at("piste_network");
        EXPECT_EQ(network.at("nodes"), 384u);
        EXPECT_EQ(network.at("ski_segments"), 705u);
        EXPECT_EQ(network.at("lifts"), 24u);
        EXPECT_EQ(network.at("route_queries"), 16u);
        EXPECT_EQ(network.at("path_queries"), 16u);
    }

    TEST(KestrelFixture, PisteNetworkAcceptsASingleZeroLengthRequest)
    {
        const auto batch = LoadDocument("cp0-piste-network-ladder.json");
        auto configuration = batch.at("configurations").at(0);
        configuration["data"]["population"] = 1u;
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        hooks.Prepare(*scene, LoadDocument("cp0-piste-network.json"), configuration.at("data"), kSeed);
        RunEditorSteps(*scene, 1);
        Json metrics = Json::object();
        Json invariants = Json::object();
        hooks.Inspect(*scene, metrics, invariants);
        EXPECT_EQ(invariants.at("piste_paths_agree"), true);
        const auto& network = metrics.at("piste_network");
        EXPECT_EQ(network.at("route_queries"), 1u);
        EXPECT_EQ(network.at("path_queries"), 1u);
        EXPECT_EQ(network.at("path_segments_returned"), 0u);
    }

    TEST(KestrelFixture, SaveAndResumeMatchesUninterruptedDigest)
    {
        const auto batch = LoadDocument("cp0-batch.json");
        const auto& baseline = batch.at("configurations").at(0);
        const u32 steps = baseline.at("engine_steps").get<u32>();
        const auto path = FreshTempDir("SaveAndResumeMatchesUninterruptedDigest") / "checkpoint.olosave";
        // Save before the first tick in order to exercise the queued fixture
        // event and also after several ticks to exercise a partially run clock.
        for (const u32 split : { 0u, steps / 3 })
        {
            auto scene = Prepare(baseline);
            RunEditorSteps(*scene, split);
            const auto midpoint = StateDigest::Compute(*scene);
            const auto save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty());
            std::vector<u8> compressed;
            ASSERT_TRUE(SaveGameFile::Compress(save, compressed));
            SaveGameHeader header;
            header.SetCompression(SaveGameCompression::Zlib);
            header.PayloadUncompressedSize = save.size();
            ASSERT_TRUE(SaveGameFile::Write(path, header, {}, {}, compressed));
            RunEditorSteps(*scene, steps - split);
            const auto uninterrupted = StateDigest::Compute(*scene);
            ASSERT_NE(midpoint, uninterrupted);

            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            std::vector<u8> payload;
            ASSERT_TRUE(SaveGameFile::ReadPayload(path, payload));
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, payload));
            ASSERT_EQ(StateDigest::Compute(*restored), midpoint);
            RunEditorSteps(*restored, steps - split);
            EXPECT_EQ(StateDigest::Compute(*restored), uninterrupted);
        }
    }

    TEST(KestrelFixture, ThousandProbeLadderRung)
    {
        const auto ladder = LoadDocument("cp0-ladder.json");
        const auto& rung = ladder.at("configurations").at(1);
        const u32 steps = rung.at("engine_steps").get<u32>();
        auto scene = Prepare(rung);
        RunEditorSteps(*scene, steps);
        CheckWork(*scene, 1000, steps);
    }
} // namespace Kestrel::Tests
