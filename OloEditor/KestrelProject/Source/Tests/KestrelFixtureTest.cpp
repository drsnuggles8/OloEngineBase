#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <cstddef>
#include <span>
#include <string>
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

        // The runner's own preparation: NewWorld, then the fixture's Prepare.
        Ref<Scene> Prepare(const Json& configuration)
        {
            return PrepareGameFixtureScene(LoadDocument("cp0-probes.json"), configuration, kSeed);
        }

        // What the runner does for a fixture command at instant 0: submit it
        // before the first step, whose command point applies it.
        template<typename T>
        std::string SubmitAtStart(Scene& scene, std::string_view name, const T& command)
        {
            const auto bytes = std::as_bytes(std::span(&command, 1));
            const auto receipt = scene.GetGameState().Commands.SubmitBytes(scene, name, bytes);
            EXPECT_TRUE(receipt.Accepted) << receipt.Reason;
            return EncodeGameCommandPayloadHex(bytes);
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
            hooks.Inspect(scene, LoadDocument("cp0-probes.json"), Json::object(), metrics, invariants);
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

    TEST(KestrelFixture, EditorRecordsPlacementBytesForOloServer)
    {
        auto configuration = LoadDocument("cp0-batch.json").at("configurations").at(0);
        Construction::PlacementCommand command;
        command.Definition = ContentRef::FromId("kestrel.building.hut");
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* definition = content->Database->Find(command.Definition);
        ASSERT_NE(definition, nullptr);
        command.QuotedCost = definition->GetInteger("Cost").value();
        command.X = 30.0f;
        command.Z = 30.0f;
        configuration["data"]["construction_site"] = true;

        auto scene = Prepare(configuration);
        const std::string payload = SubmitAtStart(*scene, Construction::kPlace, command);
        RunEditorSteps(*scene, configuration.at("engine_steps").get<u32>());
        const auto* site = Construction::Find(*scene);
        ASSERT_NE(site, nullptr);
        ASSERT_EQ(site->Buildings.Num(), 1);
        EXPECT_EQ(site->Buildings[0].Definition.ToView(), "kestrel.building.hut");
        EXPECT_EQ(site->Buildings[0].Paid, command.QuotedCost);
        RecordProperty("placement_command", std::string(Construction::kPlace));
        RecordProperty("placement_payload", payload);
        RecordProperty("placement_digest", StateDigest::Compute(*scene).ToString());

        auto largeConfiguration = configuration;
        largeConfiguration["data"]["population"] = 9'003u;
        auto largeScene = Prepare(largeConfiguration);
        (void)SubmitAtStart(*largeScene, Construction::kPlace, command);
        RunEditorSteps(*largeScene, 1);
        const auto* largeSite = Construction::Find(*largeScene);
        ASSERT_NE(largeSite, nullptr);
        ASSERT_EQ(largeSite->Buildings.Num(), 1) << "the terrain and site IDs must remain available at this probe count";
        EXPECT_TRUE(largeSite->Buildings[0].Present);

        auto refusedScene = Prepare(configuration);
        const auto* refusedSite = Construction::Find(*refusedScene);
        ASSERT_NE(refusedSite, nullptr);
        auto terrain = refusedScene->TryGetEntityWithUUID(OloEngine::UUID(refusedSite->Parcel));
        ASSERT_TRUE(terrain);
        terrain->GetComponent<TransformComponent>().Translation.x += 1.0f;
        (void)refusedScene->GetGameState().Commands.SubmitBytes(*refusedScene, Construction::kPlace, std::as_bytes(std::span(&command, 1)));
        RunEditorSteps(*refusedScene, 1);
        Json metrics = Json::object();
        Json invariants = Json::object();
        GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*refusedScene, LoadDocument("cp0-probes.json"), configuration.at("data"), metrics, invariants);
        EXPECT_EQ(metrics.at("placed_buildings"), 0);
        ASSERT_TRUE(invariants.at("placement_applied").is_string());
        EXPECT_FALSE(invariants.at("placement_applied").get_ref<const std::string&>().empty());
    }

    // The HUD's advance (KestrelHudScript.TheAdvanceDialogStopsWhereTheHeadless...)
    // as bytes for OloServer: the fixture's headless step path stops on the HUD's
    // instant at the fastest, the slowest and the top speed, and run_headless.py
    // replays the as-fast-as-possible bytes in a separate OloServer process.
    TEST(KestrelFixture, EditorRecordsAdvanceBytesForOloServer)
    {
        std::string recorded;
        for (const u32 speed : { 0u, 1u, 5u })
        {
            SCOPED_TRACE(speed);
            auto configuration = LoadDocument("cp0-batch.json").at("configurations").at(0);
            const AdvanceToCommand command{ kHudAdvanceTarget, kHudAdvanceStopMask, speed };
            auto scene = Prepare(configuration);
            const std::string payload = SubmitAtStart(*scene, Clock::kAdvanceToCommand, command);
            // As many steps as OloServer runs, or until a slower advance stops.
            const u32 serverSteps = configuration.at("engine_steps").get<u32>();
            ASSERT_GE(serverSteps, 1u);
            ASSERT_LE(serverSteps, 2'000u) << "the replay comparison steps the editor path as far as OloServer";
            u32 steps = 0;
            do
            {
                RunEditorSteps(*scene, 1);
            } while ((++steps < serverSteps || Clock::Find(*scene)->Pacing.Advancing) && steps < 2'000);
            Json metrics = Json::object();
            Json invariants = Json::object();
            GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*scene, LoadDocument("cp0-probes.json"), configuration.at("data"), metrics, invariants);
            ASSERT_EQ(invariants.at("advance_stopped"), Json(true));
            EXPECT_EQ(metrics.at("advance_stop_at"), kHudAdvanceStop);
            EXPECT_EQ(metrics.at("advance_stop_reason"), static_cast<u32>(ClockStopReason::Event));
            EXPECT_EQ(metrics.at("advance_stop_class"), static_cast<u32>(ClockEventClass::LiftsClose));
            EXPECT_EQ(invariants.at("clock_delivery"), Json(true));
            if (speed == 0)
            {
                ASSERT_EQ(steps, serverSteps);
                recorded = payload;
                RecordProperty("advance_digest", StateDigest::Compute(*scene).ToString());
            }
        }
        RecordProperty("advance_command", std::string(Clock::kAdvanceToCommand));
        RecordProperty("advance_payload", recorded);
        RecordProperty("advance_stop_at", std::to_string(kHudAdvanceStop));
        RecordProperty("advance_stop_class", std::to_string(static_cast<u32>(ClockEventClass::LiftsClose)));
    }

    TEST(KestrelFixture, PisteNetworkFixtureRunsBothQueryWorkloads)
    {
        const auto batch = LoadDocument("cp0-piste-network-ladder.json");
        auto configuration = batch.at("configurations").at(0);
        configuration["data"]["population"] = 16u;
        auto scene = PrepareGameFixtureScene(LoadDocument("cp0-piste-network.json"), configuration, kSeed);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        RunEditorSteps(*scene, 1);
        Json metrics = Json::object();
        Json invariants = Json::object();
        hooks.Inspect(*scene, LoadDocument("cp0-piste-network.json"), configuration.at("data"), metrics, invariants);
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
        auto scene = PrepareGameFixtureScene(LoadDocument("cp0-piste-network.json"), configuration, kSeed);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        RunEditorSteps(*scene, 1);
        Json metrics = Json::object();
        Json invariants = Json::object();
        hooks.Inspect(*scene, LoadDocument("cp0-piste-network.json"), configuration.at("data"), metrics, invariants);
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
