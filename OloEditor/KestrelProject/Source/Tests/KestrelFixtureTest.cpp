#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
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

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/jit/jit.h>
#include <mono/metadata/class.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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

        // How long a lift's test takes from here on: it opens by itself afterwards.
        void TestsFor(Scene& scene, u32 seconds)
        {
            auto sites = scene.GetAllEntitiesWith<KestrelConstructionComponent>();
            sites.get<KestrelConstructionComponent>(*sites.begin()).TestDurationSeconds = seconds;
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
        auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, 30.0f, 30.0f);
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto* definition = content->Database->Find(command.Definition);
        ASSERT_NE(definition, nullptr);
        command.QuotedCost = definition->GetInteger("Cost").value();
        configuration["data"]["construction_site"] = true;

        auto scene = Prepare(configuration);
        const std::string payload = SubmitAtStart(*scene, Construction::kPlace, command);
        RunEditorSteps(*scene, configuration.at("engine_steps").get<u32>());
        const auto* site = Construction::Find(*scene);
        ASSERT_NE(site, nullptr);
        ASSERT_EQ(site->Records.Num(), 1);
        EXPECT_EQ(site->Records[0].Definition.ToView(), "kestrel.building.hut");
        EXPECT_EQ(site->Records[0].Paid, command.QuotedCost);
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
        ASSERT_EQ(largeSite->Records.Num(), 1) << "the terrain and site IDs must remain available at this probe count";
        EXPECT_TRUE(largeSite->Records[0].Present);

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

    TEST(KestrelFixture, FirstDescentFollowsOneSkierFromTheQueueBackToTheTow)
    {
        const auto fixture = LoadDocument("cp1-first-descent.json");
        const auto config = LoadDocument("cp1-first-descent-day.json").at("configurations").at(0);
        auto scene = PrepareGameFixtureScene(fixture, config, kSeed);
        const SceneSession session(*scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_TRUE(site);
        ASSERT_EQ(site->Records.Num(), 2);
        ASSERT_TRUE(site->TerrainFingerprint);
        const auto built = LiftTool::FindBuilt(*scene, site->Records[0].Id);
        ASSERT_TRUE(built);
        const auto& piste = site->Records[1];
        EXPECT_EQ(piste.Trail.From, built->Top);
        EXPECT_EQ(piste.Trail.To, built->Bottom);
        EXPECT_EQ(piste.Trail.Name.ToView(), "Larch Meadow");

        // Test the authored opening shot against the actual ground. It
        // stands above the slope and looks down the valley, the tow's top in front.
        const auto camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        ASSERT_EQ(camera.GetUUID(), UUID(173'000'000'000'001));
        auto lens = camera.GetComponent<CameraComponent>().Camera;
        lens.SetViewportSize(1920, 1080);
        const auto view = glm::inverse(camera.GetComponent<TransformComponent>().GetTransform());
        const auto viewProjection = lens.GetProjection() * view;
        const auto& line = site->Records[0].Shape.Points;
        const auto base = Construction::GroundHeight(*scene, line[0]);
        const auto summit = Construction::GroundHeight(*scene, line.Last());
        ASSERT_TRUE(base && summit);
        EXPECT_GT(*summit, *base);
        const auto project = [&](glm::vec2 p, f32 y)
        {
            return viewProjection * glm::vec4(p.x, y, p.y, 1.0f);
        };
        const auto top = project(line.Last(), *summit);
        const auto bottom = project(line[0], *base);
        for (const auto& clip : { top, bottom })
        {
            ASSERT_GT(clip.w, 0.0f);
            EXPECT_LT(std::abs(clip.x), clip.w);
            EXPECT_LT(std::abs(clip.y), clip.w);
            EXPECT_LT(std::abs(clip.z), clip.w);
        }
        const f32 topY = 0.5f - 0.5f * top.y / top.w;
        const f32 bottomY = 0.5f - 0.5f * bottom.y / bottom.w;
        EXPECT_GT(topY, bottomY);
        RecordProperty("summit_screen_x", std::to_string(0.5f + 0.5f * top.x / top.w));
        RecordProperty("base_screen_x", std::to_string(0.5f + 0.5f * bottom.x / bottom.w));
        RecordProperty("summit_screen_y", std::to_string(topY));
        RecordProperty("base_screen_y", std::to_string(bottomY));
        RecordProperty("rise_m", std::to_string(*summit - *base));
        EXPECT_TRUE(piste.EverOpened);
        EXPECT_TRUE(site->Records[0].EverOpened);
        const auto* lifts = Lifts::Find(*scene);
        ASSERT_TRUE(lifts);
        EXPECT_EQ(lifts->Staffing, Lifts::StaffingPolicy::FixtureSatisfied);
        const auto* tow = Lifts::FindLift(*lifts, built->Segment);
        ASSERT_TRUE(tow);
        EXPECT_EQ(Lifts::StatusAt(*scene, *tow, Clock::Now(*scene)).Cause, Lifts::StopCause::AfterHours);
        EXPECT_FALSE(scene->GetGameState().Commands.Submit(*scene, Construction::kUndo, Construction::ObjectCommand{ piste.Id }).Accepted);
        EXPECT_FALSE(scene->GetGameState().Commands.Submit(*scene, Construction::kDemolish, Construction::ObjectCommand{ built->Record }).Accepted);

        // Only count an ID if it went through every activity in order. Never
        // infer a return by comparing aggregate arrivals and boardings.
        std::unordered_map<u64, u32> stages;
        u64 returned = 0;
        for (u32 step = 0; step < config.at("engine_steps").get<u32>(); ++step)
        {
            RunEditorSteps(*scene, 1);
            const auto* guests = Guests::Find(*scene);
            if (!guests)
                continue;
            // They decide to come before the lifts open, and are on their way until then (#2209).
            if (Clock::Now(*scene) <= 8 * 3600 + 30 * 60)
            {
                const auto census = Guests::CensusOf(*guests);
                EXPECT_EQ(census.Present, census.OnTheWay);
            }
            for (u32 i = tow->QueueHead; i < static_cast<u32>(tow->Queue.Num()); ++i)
            {
                const auto id = tow->Queue[static_cast<i32>(i)].Id;
                auto& stage = stages[id];
                if (stage == 0)
                    stage = 1;
                if (stage == 3 && !returned)
                    returned = id;
            }
            for (u32 i = tow->LineHead; i < static_cast<u32>(tow->Line.Num()); ++i)
            {
                auto& stage = stages[tow->Line[static_cast<i32>(i)].Id];
                if (stage == 1)
                    stage = 2;
            }
            for (const auto& guest : guests->Present)
            {
                if (stages[guest.Id] == 2 && guest.Act == Guests::Activity::Skiing && guest.Rides && guest.Home == built->Bottom)
                    stages[guest.Id] = 3;
            }
        }
        RecordProperty("returning_guest", std::to_string(returned));
        EXPECT_NE(returned, 0u);
        EXPECT_EQ(Clock::Now(*scene), 18 * 3600u);
        const auto* guests = Guests::Find(*scene);
        ASSERT_TRUE(guests);
        EXPECT_TRUE(guests->Sources.IsEmpty());
        EXPECT_GT(guests->ArrivedToday, 0u);
        // Departed records stay addressable for the rest of the day.
        EXPECT_EQ(Guests::CensusOf(*guests).Present, 0u);
        EXPECT_EQ(tow->QueueLength() + tow->OnLine(), 0u);
        EXPECT_EQ(guests->LeftToday[static_cast<u32>(Guests::Departure::Recovered)], 0u);
        Json metrics = Json::object(), invariants = Json::object();
        GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*scene, fixture, config.at("data"), metrics, invariants);
        for (const auto& [name, result] : invariants.items())
            EXPECT_EQ(result, Json(true)) << name << " " << metrics.dump();
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    TEST(KestrelFixture, FirstDescentManagedPanelReadsTheBuiltRoute)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        auto scene = PrepareGameFixtureScene(LoadDocument("cp1-first-descent.json"),
                                             LoadDocument("cp1-first-descent-day.json").at("configurations").at(0), kSeed);
        ResetWaterSystems();
        RunEditorSteps(*scene, 1);
        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        auto* method = checks.GetMethod("CheckFirstDescent", 1);
        ASSERT_NE(method, nullptr);
        const auto check = [&](u32 fixtureStaffing)
        {
            void* args[] = { &fixtureStaffing };
            ScriptEngine::OnRuntimeStart(scene.Raw());
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, args, &threw);
            ScriptEngine::OnRuntimeStop();
            EXPECT_FALSE(threw) << "CheckFirstDescent reports the failed view or command in the Mono log.";
        };
        check(1);
        auto& queue = scene->GetGameState().Commands;
        const auto receipt = queue.Submit(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 0, 0 });
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        RunEditorSteps(*scene, 1);
        ASSERT_EQ(queue.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
        check(0);
    }

    namespace
    {
        // Call the real collapsed piste panel without adding a test entry point
        // to the shipped script assembly. Refresh from the current published rows. The panel
        // says why the piste does not work in the module's own words (#2177), which name `cause`
        // first or, without one, no trouble with the way back.
        void CheckPistePanel(const Scene& scene, u64 id, std::optional<Problems::Cause> cause)
        {
            SCOPED_TRACE(id);
            const auto about = Problems::About(scene, id);
            if (cause)
            {
                ASSERT_FALSE(about.IsEmpty());
                EXPECT_EQ(about[0].Cause, *cause) << about[0].Why.ToView();
            }
            else
            {
                EXPECT_TRUE(std::ranges::none_of(about, [](const Problems::Problem& problem)
                                                 { return problem.Cause == Problems::Cause::ReturnClosed || problem.Cause == Problems::Cause::NoReturn; }));
            }
            const std::string expected(about.IsEmpty() ? std::string_view("Guests can ski on it and get back") : about[0].Why.ToView());
            ScriptClass resort("Kestrel.UI", "NativeResort");
            ScriptClass hud("Kestrel.UI", "KestrelHud");
            ASSERT_NE(resort.GetMonoClass(), nullptr);
            ASSERT_NE(hud.GetMonoClass(), nullptr);
            auto* ctor = resort.GetMethod(".ctor", 3);
            auto* refresh = resort.GetMethod("Refresh", 0);
            auto* find = resort.GetMethod("FindBuilding", 1);
            auto* route = hud.GetMethod("RoutePanel", 4);
            ASSERT_NE(ctor, nullptr);
            ASSERT_NE(refresh, nullptr);
            ASSERT_NE(find, nullptr);
            ASSERT_TRUE(ScriptClass::IsMethodStatic(route));

            auto* view = mono_object_new(mono_domain_get(), resort.GetMonoClass());
            ASSERT_NE(view, nullptr);
            const std::unique_ptr<void, decltype(&mono_gchandle_free_v2)> pin(mono_gchandle_new_v2(view, true), mono_gchandle_free_v2);
            ASSERT_TRUE(pin);
            void* defaults[] = { nullptr, nullptr, nullptr };
            bool threw = false;
            (void)resort.InvokeMethod(view, ctor, defaults, &threw);
            ASSERT_FALSE(threw);
            (void)resort.InvokeMethod(view, refresh, nullptr, &threw);
            ASSERT_FALSE(threw);
            void* lookup[] = { &id };
            auto* row = resort.InvokeMethod(view, find, lookup, &threw);
            ASSERT_FALSE(threw);
            ASSERT_NE(row, nullptr);
            bool isLift = false, expanded = false;
            void* args[] = { view, row, &isLift, &expanded };
            auto* panel = hud.InvokeMethod(nullptr, route, args, &threw);
            ASSERT_FALSE(threw);
            ASSERT_NE(panel, nullptr);
            auto* field = mono_class_get_field_from_name(mono_object_get_class(panel), "Summary");
            ASSERT_NE(field, nullptr);
            MonoString* summary = nullptr;
            mono_field_get_value(panel, field, &summary);
            ASSERT_NE(summary, nullptr);
            const std::unique_ptr<char, decltype(&mono_free)> text(mono_string_to_utf8(summary), mono_free);
            ASSERT_TRUE(text);
            const std::string_view lines(text.get());
            const auto first = lines.find('\n');
            ASSERT_NE(first, std::string_view::npos) << lines;
            const auto connection = lines.substr(first + 1);
            EXPECT_EQ(connection.substr(0, connection.find('\n')), expected);
        }
    } // namespace

    TEST(KestrelFixture, FirstDescentPanelIgnoresAClosedJunctionOnAShorterReturn)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        auto scene = PrepareGameFixtureScene(WithAutumnSnow(LoadDocument("cp0-start-january.json")),
                                             LoadDocument("cp0-start-batch.json").at("configurations").at(0), kSeed);
        const SceneSession session(*scene);
        CoverWithSnow(*scene); // enough for a run of any class (#2169)
        UseOneTickPerStep(*scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_TRUE(site);
        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        auto& queue = scene->GetGameState().Commands;
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = queue.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            RunEditorSteps(*scene, 1);
            const auto result = queue.GetOutcome(receipt.Id);
            ASSERT_EQ(result.Status, GameCommandStatus::Applied) << result.Reason;
        };
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto tow = LiftTool::FindBuilt(*scene, site->Records.Last().Id);
        ASSERT_TRUE(tow);
        TestsFor(*scene, 3'600); // it is still testing when the panel asks
        // A shorter path with two open edges is unusable while its intermediate
        // junction follows the testing lift. Only the two stations are exempt.
        namespace N = PisteNetwork;
        const N::Node junction{ 900, { FirstDescent::kBase.X + 4'200, (FirstDescent::kBase.Z + FirstDescent::kTowTop.Z) / 2 }, N::NodeKind::Junction, tow->Record };
        ASSERT_NO_FATAL_FAILURE(apply(N::kEditNode, junction));
        const auto bypass = [&](N::Link edge)
        {
            const auto& nodes = N::Find(*scene)->GetNodes();
            N::CorridorEdit corridor;
            corridor.Edge = edge;
            corridor.SampleCount = 2;
            corridor.Samples[0] = { nodes.at(edge.From).Position, 1000, 600 };
            corridor.Samples[1] = { nodes.at(edge.To).Position, 0, 600 };
            apply(N::kEditCorridor, corridor);
        };
        ASSERT_NO_FATAL_FAILURE(bypass({ 901, tow->Top, junction.Key, 20, 10 }));
        ASSERT_NO_FATAL_FAILURE(bypass({ 902, junction.Key, tow->Bottom, 20, 10 }));
        ASSERT_NO_FATAL_FAILURE(apply(N::kBuildTrail, FirstDescent::Run(*scene, *tow)));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ tow->Record }));
        auto* nextReturn = checks.GetMethod("CheckNextReturn", 2);
        ASSERT_NE(nextReturn, nullptr);
        u64 lift = tow->Record;
        u64 expected = site->Records.Last().Id;
        void* args[] = { &lift, &expected };
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, nextReturn, args, &threw);
        EXPECT_FALSE(threw) << "expected return " << expected;
    }

    TEST(KestrelFixture, FirstDescentPanelFollowsTheSelectedBranchAndItsClosures)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        auto scene = PrepareGameFixtureScene(WithAutumnSnow(LoadDocument("cp0-start-january.json")),
                                             LoadDocument("cp0-start-batch.json").at("configurations").at(0), kSeed);
        const SceneSession session(*scene);
        CoverWithSnow(*scene); // enough for a run of any class (#2169)
        UseOneTickPerStep(*scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_TRUE(site);
        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        auto* method = checks.GetMethod("CheckReturnLink", 2);
        ASSERT_NE(method, nullptr);
        const auto check = [&](u64 id, u32 expected)
        {
            void* args[] = { &id, &expected };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, args, &threw);
            EXPECT_FALSE(threw) << "record " << id << ", expected link " << expected;
        };
        auto& queue = scene->GetGameState().Commands;
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = queue.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            RunEditorSteps(*scene, 1);
            const auto result = queue.GetOutcome(receipt.Id);
            ASSERT_EQ(result.Status, GameCommandStatus::Applied) << result.Reason;
        };
        const auto build = [&](PisteNetwork::TrailCommand trail, std::string_view name)
        {
            ASSERT_LT(name.size(), trail.Name.size());
            trail.Name.fill(0);
            std::ranges::copy(name, trail.Name.begin());
            const auto quote = Construction::GetTrailPreview(*scene, trail);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            trail.TerrainSource = quote.Required.TerrainSource;
            trail.ForestSource = quote.Required.ForestSource;
            apply(PisteNetwork::kBuildTrail, trail);
        };
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto tow = LiftTool::FindBuilt(*scene, site->Records.Last().Id);
        ASSERT_TRUE(tow);
        auto run = FirstDescent::Run(*scene, *tow);
        auto upper = run;
        upper.Count = 3;
        upper.Points[2] = { (run.Points[1].X + run.Points[2].X) / 2, (run.Points[1].Z + run.Points[2].Z) / 2 };
        // An independent side piste owns the join between both halves.
        // Neither half can reopen that node by opening its own edges.
        auto spur = run;
        spur.From = spur.To = 0;
        spur.Count = 2;
        spur.Points[0] = upper.Points[2];
        spur.Points[1] = { upper.Points[2].X - 4'000, upper.Points[2].Z };
        spur.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
        ASSERT_NO_FATAL_FAILURE(build(spur, "Side Meadow"));
        const u64 side = site->Records.Last().Id;
        glm::vec3 join{ upper.Points[2].X / 100.0f, 0.0f, upper.Points[2].Z / 100.0f };
        upper.To = PisteNetwork::SnapTrailPoint(*scene, join);
        ASSERT_NE(upper.To, 0u);
        ASSERT_NO_FATAL_FAILURE(build(upper, "High Meadow"));
        const u64 high = site->Records.Last().Id;
        check(tow->Record, 1); // No way back yet.
        check(high, 1);
        auto lower = run;
        lower.From = upper.To;
        lower.Count = 3;
        lower.Points[0] = upper.Points[2];
        lower.Points[1] = run.Points[2];
        lower.Points[2] = run.Points[3];
        ASSERT_NO_FATAL_FAILURE(build(lower, "Low Meadow"));
        const u64 low = site->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ tow->Record }));
        auto* nextReturn = checks.GetMethod("CheckNextReturn", 2);
        ASSERT_NE(nextReturn, nullptr);
        for (u64 id : { high, side, low, u64{ 0 } })
        {
            u64 lift = tow->Record;
            void* args[] = { &lift, &id };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, nextReturn, args, &threw);
            EXPECT_FALSE(threw) << "expected return " << id;
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ id ? id : lift }));
        }
        for (const auto id : { tow->Record, high, low })
            check(id, 0);

        // A separate run down the other side of the lift must earn its own green.
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        for (const sizet corner : { sizet{ 1 }, sizet{ 2 } })
            run.Points[corner].X = 2 * FirstDescent::kBase.X - run.Points[corner].X;
        ASSERT_NO_FATAL_FAILURE(build(run, "West Meadow"));
        const u64 west = site->Records.Last().Id;
        check(west, 3);
        check(tow->Record, 0);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ west }));
        check(west, 0);
        // Outside operating hours the panel explains the lift stop first.
        RunEditorSteps(*scene, 540);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ low, Construction::Weather }));
        check(high, 3);
        check(low, 3);
        CheckPistePanel(*scene, high, Problems::Cause::ReturnClosed);
        check(tow->Record, 0);
        check(west, 0);
        CheckPistePanel(*scene, west, std::nullopt);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ west, Construction::Weather }));
        check(tow->Record, 3);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ low, 0 }));
        CheckPistePanel(*scene, high, std::nullopt);
        check(tow->Record, 0);
        check(west, 3);

        // Let guests leave before replacing the split course on the same ground.
        RunEditorSteps(*scene, 540);
        for (const auto id : { low, high, side })
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kDemolish, Construction::ObjectCommand{ id }));
        check(tow->Record, 3);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *tow)));
        const u64 direct = site->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ direct }));
        check(direct, 0);
        check(west, 3);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ west, 0 }));
        check(west, 0);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kClose, Construction::ObjectCommand{ west }));
        check(west, 3);
        check(tow->Record, 0);
    }
#endif

    TEST(KestrelFixture, FirstDescentSandboxAutomaticallyStaffsTheOpenTow)
    {
        const auto fixture = WithAutumnSnow(LoadDocument("cp0-start-january.json"));
        auto scene = PrepareGameFixtureScene(fixture, LoadDocument("cp0-start-batch.json").at("configurations").at(0), kSeed);
        const SceneSession session(*scene);
        UseOneTickPerStep(*scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_TRUE(site);
        ASSERT_TRUE(site->Records.IsEmpty());
        auto& queue = scene->GetGameState().Commands;
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = queue.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            RunEditorSteps(*scene, 1);
            const auto result = queue.GetOutcome(receipt.Id);
            ASSERT_EQ(result.Status, GameCommandStatus::Applied) << result.Reason;
        };
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto built = LiftTool::FindBuilt(*scene, site->Records.Last().Id);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 trail = site->Records.Last().Id;
        EXPECT_FALSE(queue.Submit(*scene, Construction::kUndo, Construction::ObjectCommand{ built->Record }).Accepted);
        EXPECT_FALSE(queue.Submit(*scene, Construction::kTest, Construction::ObjectCommand{ trail }).Accepted);
        const u32 testSeconds = site->TestDurationSeconds;
        TestsFor(*scene, 3'600); // undone during its test: after it the lift opens
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ built->Record }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kUndo, Construction::ObjectCommand{ trail }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kUndo, Construction::ObjectCommand{ built->Record }));
        const auto* book = Ledger::FindBook(*Ledger::Find(*scene), Construction::kBook);
        ASSERT_TRUE(book);
        EXPECT_EQ(Ledger::Balance(*book, Ledger::Account::Cash), Ledger::ToMinorUnits(site->OpeningCapital - site->TestCost));
        for (const auto id : { built->Record, trail })
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kRedo, Construction::ObjectCommand{ id }));
        // The lift panel opens its return piste directly after the tow test.
        TestsFor(*scene, testSeconds);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ built->Record }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ trail }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ built->Record }));
        RunEditorSteps(*scene, 540);
        const auto* lifts = Lifts::Find(*scene);
        ASSERT_TRUE(lifts);
        const auto* lift = Lifts::FindLift(*lifts, built->Segment);
        ASSERT_TRUE(lift);
        EXPECT_EQ(lifts->Staffing, Lifts::StaffingPolicy::Required);
        EXPECT_EQ(lifts->OperatorLimit, Lifts::kMaxLifts);
        EXPECT_EQ(lifts->Roster.Hired, 1u);
        EXPECT_EQ(Lifts::StatusAt(*scene, *lift, Clock::Now(*scene)).State, Lifts::LiftState::Running);
        EXPECT_GT(lift->BoardedToday, 0u);
        ASSERT_TRUE(Guests::Find(*scene));
        EXPECT_GT(Guests::Find(*scene)->ArrivedToday, 0u);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ built->Record, Construction::Weather }));
        EXPECT_EQ(Lifts::StatusAt(*scene, *lift, Clock::Now(*scene)).Cause, Lifts::StopCause::TemporaryClosure);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ built->Record, 0 }));
        EXPECT_EQ(Lifts::StatusAt(*scene, *lift, Clock::Now(*scene)).State, Lifts::LiftState::Running);

        // A paid structural change cannot leave the old lift's joins behind.
        auto replacement = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"),
                                                 site->Records[0].Paid, std::array{ FirstDescent::Metres(FirstDescent::kBase), glm::mix(FirstDescent::Metres(FirstDescent::kBase), FirstDescent::Metres(FirstDescent::kTowTop), 0.8f) }, 2.0f);
        replacement.Object = built->Record;
        EXPECT_FALSE(queue.Submit(*scene, Construction::kModify, replacement).Accepted);
        // Let the last guests leave before measuring demolition in isolation.
        RunEditorSteps(*scene, 540);
        ASSERT_GE(Clock::Now(*scene), 18 * 3600u);
        EXPECT_EQ(Guests::CensusOf(*Guests::Find(*scene)).Present, 0u);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kClose, Construction::ObjectCommand{ trail }));
        EXPECT_FALSE(queue.Submit(*scene, Construction::kUndo, Construction::ObjectCommand{ trail }).Accepted);
        const auto cash = [&]()
        { return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*scene), Construction::kBook), Ledger::Account::Cash); };
        const i64 before = cash();
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kDemolish, Construction::ObjectCommand{ trail }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kDemolish, Construction::ObjectCommand{ built->Record }));
        EXPECT_EQ(cash(), before - 2 * Ledger::ToMinorUnits(site->DemolitionCost));
        EXPECT_TRUE(site->Records.IsEmpty());
    }
} // namespace Kestrel::Tests
