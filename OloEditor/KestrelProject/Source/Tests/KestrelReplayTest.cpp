#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
//
// Command traces and deterministic replay (issue #1849), and the FOUNDATION
// INVARIANCE SUITE.
//
// One recorded trace is replayed under every way of running a world that must not
// change it (constitution principle 5, G-17, D-4): every speed, the wall-clock step
// budget, a moving camera, the rendering presets, the editor's fixed-step path
// against the headless one, and the guest crowd presenting every frame with the
// camera still and moving (#1863: render proxies on and off). Each variant must reach the recorded digest at every
// checkpoint. run_headless.py replays the same trace in a separate OloServer
// process, which is the interactive-versus-headless check across processes.
//
// HOW A LATER SYSTEM JOINS THE SUITE: add a row to kScenarios below whose recorder
// drives the new system through its commands (see RecordFoundationTrace). Every
// variant then runs against it. A system that runs only on authored scene content
// names that scene in its fixture (fixture "scene", schema 2).

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/KestrelModule.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#ifdef OLO_PLATFORM_WINDOWS // the shell and its saves are built only there
#include "Kestrel/Playtest/ResortSaves.h"
#endif
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"
#include "OloEngine/Feedback/FeedbackClient.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kSeed = 42;
        constexpr f32 kFixedStep = 1.0f / 60.0f;
        constexpr u64 kProbe0 = 18'480'000;
        // An hour between checkpoints: the foundation trace spans most of a day.
        constexpr u64 kHourCheckpoints = 3600;

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }

        Json FoundationFixture()
        {
            return LoadDocument("cp0-probes.json");
        }

        Json FoundationConfiguration()
        {
            auto configuration = LoadDocument("cp0-batch.json").at("configurations").at(0);
            configuration["data"]["construction_site"] = true;
            return configuration;
        }

        template<typename T>
        std::vector<std::byte> Bytes(const T& payload)
        {
            const auto bytes = std::as_bytes(std::span(&payload, 1));
            return { bytes.begin(), bytes.end() };
        }

        template<typename T>
        GameCommandReceipt Submit(Scene& scene, std::string_view name, const T& payload)
        {
            auto receipt = scene.GetGameState().Commands.Submit(scene, name, payload);
            EXPECT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
            return receipt;
        }

        // A lift's construction record (#1990): a straight line of the lift's type
        // and length on the fixture's flat parcel, priced by the quote. The lift
        // registers with the same length and no rise.
        Construction::PlacementCommand LiftLine(const Scene& scene, std::string_view type, f32 x, f32 z, f32 length)
        {
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, z }, glm::vec2{ x, z + length } };
            auto command = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId(type), 0, line, kLiftCorridor);
            command.QuotedCost = Construction::QuotePlacement(scene, command).Cost;
            return command;
        }

        Construction::PlacementCommand Hut(f32 x, f32 z)
        {
            auto command = Construction::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, x, z);
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(command.Definition) : nullptr;
            command.QuotedCost = definition ? definition->GetInteger("Cost").value() : 0;
            return command;
        }

        // The editor's frame loop: uneven frames into the fixed-step accumulator.
        void EditorFrame(Scene& scene, u32 frame)
        {
            static constexpr f32 kJitter[] = { 0.5f, 1.0f, 1.5f, 0.7f, 1.3f };
            scene.OnUpdateRuntimeFixed(Timestep{ kFixedStep * kJitter[frame % std::size(kJitter)] }, kFixedStep);
        }

        // The foundation scenario: a placement, probe rates, a reseed, the player's
        // speeds and pause, an engine pause with a command in it, an advance as fast
        // as possible, and a command refused at its command point. Recorded the way
        // the editor plays: uneven frames, the 8000 us step budget.
        GameTrace RecordFoundationTrace(bool initialFromSave)
        {
            const auto fixture = FoundationFixture();
            const auto configuration = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            Clock::Find(*scene)->StepBudgetMicroseconds = 8000;

            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            if (!initialFromSave)
                options.Initial = GameFixtureTraceInitial(fixture, configuration, kSeed);
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
                return {};

            u32 frame = 0;
            auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    EditorFrame(*scene, frame++);
            };
            // Two huts on one spot in one batch: the second is refused when applied.
            Submit(*scene, Construction::kPlace, Hut(30.0f, 30.0f));
            Submit(*scene, Construction::kPlace, Hut(30.0f, 30.0f));
            frames(30);
            Submit(*scene, Probe::kSetRateCommand, SetProbeRateCommand{ kProbe0, 7.5f, 0 });
            frames(30);
            Submit(*scene, Simulation::kReseedCommand,
                   ReseedFutureUncertaintyCommand{ 99, RngDomainBit(RngDomain::Weather) | RngDomainBit(RngDomain::Guests), 0 });
            frames(20);
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            frames(10);
            Submit(*scene, Probe::kSetRateCommand, SetProbeRateCommand{ kProbe0 + 1, 2.25f, 0 });
            frames(5);
            scene->SetPaused(true);
            Submit(*scene, Probe::kSetRateCommand, SetProbeRateCommand{ kProbe0 + 2, 3.0f, 0 });
            frames(3);
            scene->SetPaused(false);
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
            frames(120); // two hours
            const u64 now = Clock::Now(*scene);
            Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ now + 6 * 3600, 0, 0 });
            for (u32 i = 0; i < 5000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
                frames(1);
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 });
            frames(30);

            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& FoundationTrace()
        {
            static const GameTrace s_Trace = RecordFoundationTrace(false);
            return s_Trace;
        }

        Research::ResearchCommand ResearchOf(std::string_view id)
        {
            Research::ResearchCommand command;
            command.Node = ContentRef::FromId(id);
            const auto content = GameModuleHost::GetActiveContent();
            const auto* node = content && content->Database ? content->Database->Find(command.Node) : nullptr;
            command.QuotedCost = node ? node->GetInteger("ResearchCost").value() : 0;
            return command;
        }

        // Research (#1752): the T-bar researched twice in one batch (the second is
        // refused when applied), the ski school researched and then built, across
        // speeds and an advance. The fixture's book is too small for research, so
        // the owner's contribution is made before recording and the trace starts
        // from that saved state.
        GameTrace RecordResearchTrace()
        {
            const auto fixture = FoundationFixture();
            const auto configuration = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            Clock::Find(*scene)->StepBudgetMicroseconds = 8000;
            EXPECT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);

            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
                return {};

            u32 frame = 0;
            auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    EditorFrame(*scene, frame++);
            };
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            frames(20);
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.ski_school"));
            frames(20);
            auto school = Hut(30.0f, 30.0f);
            school.Definition = ContentRef::FromId("kestrel.building.ski_school");
            const auto content = GameModuleHost::GetActiveContent();
            school.QuotedCost = content->Database->Find(school.Definition)->GetInteger("Cost").value();
            Submit(*scene, Construction::kPlace, school);
            frames(20);
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
            frames(120); // two hours
            const u64 now = Clock::Now(*scene);
            Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ now + 4 * 3600, 0, 0 });
            for (u32 i = 0; i < 5000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
                frames(1);
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.first_aid"));
            frames(30);

            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& ResearchTrace()
        {
            static const GameTrace s_Trace = RecordResearchTrace();
            return s_Trace;
        }

        // Lifts (#1743): a rope tow and a T-bar built, tested, opened and registered,
        // a second T-bar built by the lift tool's one command (#1741), real shift contracts, mixed-skill demand, the lifts opening at
        // 08:30, a closure and reopening, the skill disruption switched off, and an
        // advance past closing time while the last queue is served. Hourly
        // checkpoints cover the queues, riders on the line and the running costs.
        GameTrace RecordLiftsTrace()
        {
            const auto fixture = FoundationFixture();
            const auto configuration = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            Clock::Find(*scene)->StepBudgetMicroseconds = 8000;
            EXPECT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);

            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
                return {};

            u32 frame = 0;
            auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    EditorFrame(*scene, frame++);
            };
            auto advance = [&](u64 target)
            {
                Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
                for (u32 i = 0; i < 20'000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
                    frames(1);
            };
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            // The T-bar's technology applies first: a lift record is quoted against it.
            frames(2);
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.rope_tow", 60.0f, 20.0f, 150.0f));
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.t_bar", 90.0f, 20.0f, 220.0f));
            frames(2);
            const auto* site = Construction::Find(*scene);
            EXPECT_EQ(site->Records.Num(), 2);
            const u64 tow = site->Records[0].Id;
            const u64 tBar = site->Records[1].Id;
            for (const u64 object : { tow, tBar })
                Submit(*scene, Construction::kTest, Construction::ObjectCommand{ object });
            using namespace PisteNetwork;
            for (const Id node : { Id{ 1 }, Id{ 2 }, Id{ 3 }, Id{ 4 } })
                Submit(*scene, kEditNode, Node{ node, { static_cast<i32>(node) * 3'000, node % 2 == 0 ? 90'000 : 0 }, NodeKind::LiftStation });
            frames(2);
            Submit(*scene, kEditLift, Link{ 501, 1, 2, 180, 100, tow });
            Submit(*scene, kEditLift, Link{ 502, 3, 4, 300, 200, tBar });
            // The lift tool's T-bar: record, stations, segment and operated lift in one
            // command, its network IDs the next free ones after the hand-made lines.
            Submit(*scene, LiftTool::kBuildCommand, LiftLine(*scene, "kestrel.lift.t_bar", 150.0f, 20.0f, 200.0f));
            frames(2);
            const u64 toolLift = Construction::Find(*scene)->Records.Last().Id;
            const auto built = LiftTool::FindBuilt(*scene, toolLift);
            EXPECT_TRUE(built.has_value()) << "the lift tool built its stations and segment";
            Submit(*scene, Construction::kTest, Construction::ObjectCommand{ toolLift });
            // The test runs take the site's TestDurationSeconds.
            frames(8);
            frames(8);
            for (const u64 object : { tow, tBar, toolLift })
                Submit(*scene, Construction::kOpen, Construction::ObjectCommand{ object });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.rope_tow"), tow, 150, 0 });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 502, ContentRef::FromId("kestrel.lift.t_bar"), tBar, 220, 0 });
            frames(2);
            Submit(*scene, Lifts::kSetDemandCommand, Lifts::SetDemandCommand{ 501, 800, 40, 30 });
            Submit(*scene, Lifts::kSetDemandCommand, Lifts::SetDemandCommand{ 502, 1'100, 20, 50 });
            if (built)
                Submit(*scene, Lifts::kSetDemandCommand, Lifts::SetDemandCommand{ built->Segment, 700, 30, 40 });
            frames(5);

            advance(9 * 3'600);
            const auto expectCoverage = [&](u32 operators)
            {
                const auto* pool = Lifts::Find(*scene);
                ASSERT_NE(pool, nullptr);
                ASSERT_EQ(pool->Operated.Num(), 3);
                EXPECT_EQ(pool->Staffing, Lifts::StaffingPolicy::Required);
                EXPECT_EQ(pool->Roster.Hired, operators);
                u32 running = 0;
                for (const auto& lift : pool->Operated)
                {
                    const auto status = Lifts::StatusOf(*scene, lift);
                    if (status.State == Lifts::LiftState::Running)
                        ++running;
                    else
                        EXPECT_EQ(status.Cause, Lifts::StopCause::NoOperators);
                }
                EXPECT_EQ(running, operators);
            };
            expectCoverage(3);
            Submit(*scene, Lifts::kSetOperatorLimitCommand, Lifts::SetOperatorLimitCommand{ 1 });
            frames(2);
            expectCoverage(1);
            advance(10 * 3'600);
            expectCoverage(1);
            Submit(*scene, Lifts::kSetOperatorLimitCommand, Lifts::SetOperatorLimitCommand{ Lifts::kMaxLifts });
            // An advance ends paused: the player picks a speed, then closes the T-bar
            // mid-morning and runs its test again before reopening it.
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 });
            frames(2);
            expectCoverage(3);
            Submit(*scene, Construction::kClose, Construction::ObjectCommand{ tBar });
            frames(10);
            Submit(*scene, Construction::kTest, Construction::ObjectCommand{ tBar });
            frames(8);
            Submit(*scene, Construction::kOpen, Construction::ObjectCommand{ tBar });
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
            frames(40);
            Submit(*scene, Lifts::kSetLoadingDisruptionCommand, Lifts::LoadingDisruptionCommand{ 0, 0 });
            advance(17 * 3'600);
            const auto* lifts = Lifts::Find(*scene);
            EXPECT_TRUE(lifts && lifts->Operated.Num() == 3 && lifts->Operated[1].BoardedToday > 0) << "the T-bar carried riders";
            EXPECT_TRUE(lifts && lifts->Operated.Num() == 3 && lifts->Operated[2].BoardedToday > 0) << "the tool-built T-bar carried riders";
            advance(19 * 3'600);

            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& LiftsTrace()
        {
            static const GameTrace s_Trace = RecordLiftsTrace();
            return s_Trace;
        }

        // Guests (#1745): a base area, a rope tow and a T-bar with blue and red runs,
        // one run bound to a trail record of its own, day visitors arriving through the
        // morning, a price change, the run closed and reopened, and an advance past
        // closing while the last guests go home. Hourly checkpoints cover every
        // guest's choices, the queues and the pass revenue.
        // With a ski patrol (#1857) the same day has a crew that sweeps the runs,
        // two casualties, one beyond the crew's reach at once, and a policy change. The
        // ski school (#1859) is in both, and the reputation (#1860) counts the patrolled
        // day and closes it at midnight, so that one has all three together.
        template<bool WithPatrol>
        GameTrace RecordGuestsTrace()
        {
            const auto fixture = FoundationFixture();
            const auto configuration = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            Clock::Find(*scene)->StepBudgetMicroseconds = 8000;
            EXPECT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);
            // Before the recorder starts: no command switches it on, and the trace begins from a save.
            if constexpr (WithPatrol)
                (void)Reputation::Ensure(*scene);

            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
                return {};

            u32 frame = 0;
            auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    EditorFrame(*scene, frame++);
            };
            auto advance = [&](u64 target)
            {
                Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
                for (u32 i = 0; i < 20'000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
                    frames(1);
            };
            using namespace PisteNetwork;
            std::map<Id, Point> at;
            auto node = [&](Id id, i32 x, i32 z, NodeKind kind)
            {
                at[id] = { x, z };
                Submit(*scene, kEditNode, Node{ id, { x, z }, kind });
            };
            // A corridor now and its named piste once the corridor is applied: the
            // queue checks a piste's segments at submission.
            std::vector<PisteEdit> pistes;
            auto run = [&](Id id, Id from, Id to, u32 travel, std::string_view rating, u64 object = 0)
            {
                CorridorEdit corridor;
                corridor.Edge = { id, from, to, travel, 100, object };
                corridor.SampleCount = 3;
                corridor.Samples[0] = { at[from], 90'000, 3'000 };
                corridor.Samples[1] = { { (at[from].X + at[to].X) / 2 + static_cast<i32>(id % 5) * 1'000, (at[from].Z + at[to].Z) / 2 }, 80'000, 3'000 };
                corridor.Samples[2] = { at[to], 70'000, 3'000 };
                Submit(*scene, kEditCorridor, corridor);
                PisteEdit piste;
                piste.Key = id;
                piste.SegmentCount = 1;
                piste.Segments[0] = id;
                const std::string name = std::format("Run {}", id);
                std::copy_n(name.data(), name.size(), piste.Name.data());
                std::copy_n(rating.data(), rating.size(), piste.Advertised.data());
                std::copy_n(rating.data(), rating.size(), piste.Assessed.data());
                std::copy_n(rating.data(), rating.size(), piste.Current.data());
                pistes.push_back(piste);
            };

            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.ski_school"));
            Submit(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            // The T-bar's line is placed once its research has been applied.
            frames(2);
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.rope_tow", 60.0f, 20.0f, 200.0f));
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.t_bar", 90.0f, 20.0f, 220.0f));
            {
                const std::array<glm::vec2, 2> line{ glm::vec2{ 120.0f, 20.0f }, glm::vec2{ 120.0f, 170.0f } };
                auto command = Construction::ShapeAt(Construction::Kind::Trail, ContentRef::FromId("kestrel.work.trail"), 0, line, 3.0f);
                command.QuotedCost = Construction::QuotePlacement(*scene, command).Cost;
                Submit(*scene, Construction::kPlace, command);
            }
            Submit(*scene, Construction::kPlace, Hut(30.0f, 30.0f));
            // A ski school at the same node (#1859), sold and staffed during the day.
            {
                auto command = Construction::BuildingAt(ContentRef::FromId(SkiSchool::kBuilding), 0, 30.0f, 50.0f);
                command.QuotedCost = Construction::QuotePlacement(*scene, command).Cost;
                Submit(*scene, Construction::kPlace, command);
            }
            frames(2);
            const auto* site = Construction::Find(*scene);
            EXPECT_EQ(site->Records.Num(), 5);
            if (site->Records.Num() != 5)
                return {};
            const u64 school = site->Records[4].Id;
            const u64 hut = site->Records[3].Id;
            const u64 tow = site->Records[0].Id;
            const u64 tBar = site->Records[1].Id;
            const u64 trail = site->Records[2].Id;
            for (const u64 object : { tow, tBar })
                Submit(*scene, Construction::kTest, Construction::ObjectCommand{ object });
            node(1, 0, 0, NodeKind::Access);
            node(10, 20'000, 10'000, NodeKind::LiftStation);
            node(11, 20'000, 90'000, NodeKind::LiftStation);
            node(20, 40'000, 10'000, NodeKind::LiftStation);
            node(21, 40'000, 90'000, NodeKind::LiftStation);
            frames(2);
            Submit(*scene, kEditLift, Link{ 501, 10, 11, 180, 100, tow });
            Submit(*scene, kEditLift, Link{ 502, 20, 21, 300, 200, tBar });
            run(601, 1, 10, 60, "kestrel.piste_rule.eu_blue");
            run(602, 10, 1, 60, "kestrel.piste_rule.eu_blue");
            run(603, 1, 20, 90, "kestrel.piste_rule.eu_blue");
            run(604, 20, 1, 90, "kestrel.piste_rule.eu_blue");
            run(605, 11, 10, 240, "kestrel.piste_rule.eu_blue", trail);
            run(606, 11, 10, 180, "kestrel.piste_rule.eu_red");
            run(607, 21, 20, 300, "kestrel.piste_rule.eu_blue");
            run(608, 21, 10, 200, "kestrel.piste_rule.eu_red");
            frames(2);
            for (const PisteEdit& piste : pistes)
                Submit(*scene, kEditPiste, piste);
            frames(6);
            for (const u64 object : { tow, tBar, trail, hut, school })
                Submit(*scene, Construction::kOpen, Construction::ObjectCommand{ object });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.rope_tow"), tow, 200, 0 });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 502, ContentRef::FromId("kestrel.lift.t_bar"), tBar, 220, 0 });
            Submit(*scene, Guests::kSetArrivalsCommand, Guests::SetArrivalsCommand{ 1, 700, 35, 40 });
            if constexpr (WithPatrol)
                Submit(*scene, Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, 1, 0, 0 });
            frames(5);

            advance(10 * 3'600);
            if constexpr (WithPatrol)
            {
                // Two guests fall on the busiest runs, whoever skis them at this instant.
                u32 hurt = 0;
                for (const u64 on : { 607ull, 605ull, 606ull, 608ull })
                {
                    const auto* skiers = Guests::Find(*scene);
                    if (hurt < 2 && std::ranges::any_of(skiers->Present, [on](const Guests::Guest& guest)
                                                        { return guest.Act == Guests::Activity::Skiing && guest.Where == on && guest.Day.Injured == 0; }))
                    {
                        Submit(*scene, Guests::kInjureSkierCommand, Guests::InjureSkierCommand{ on });
                        ++hurt;
                    }
                }
                EXPECT_EQ(hurt, 2u) << "two of the four long runs have a skier at ten";
                frames(2);
                Submit(*scene, Patrol::kSetRunSweepCommand, Patrol::SetRunSweepCommand{ 605, static_cast<u32>(Patrol::SweepOrder::First), 0 });
            }
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 3, 0 });
            frames(2);
            Submit(*scene, Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 900 });
            Submit(*scene, SkiSchool::kSetLessonPriceCommand, SkiSchool::SetLessonPriceCommand{ 200 });
            Submit(*scene, SkiSchool::kSetInstructorsCommand, SkiSchool::SetInstructorsCommand{ school, 4, 0 });
            Submit(*scene, Construction::kSetClosures, Construction::ClosuresCommand{ trail, 1, 0 });
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
            frames(60);
            Submit(*scene, Construction::kSetClosures, Construction::ClosuresCommand{ trail, 0, 0 });
            advance(18 * 3'600);
            const auto* guests = Guests::Find(*scene);
            EXPECT_TRUE(guests && guests->Day.Meals > 0) << "the replay exercises the lunch stop";
            const auto* office = SkiSchool::Find(*scene);
            EXPECT_TRUE(office && SkiSchool::DeskOf(*scene, *office).Today.Learned > 0) << "and the ski school";
            EXPECT_TRUE(guests && guests->ArrivedToday > 300 && guests->RidesToday > 1'000) << "the guests skied the day";
            if constexpr (WithPatrol)
            {
                const auto response = Patrol::ResponseOf(*scene);
                EXPECT_TRUE(response && response->Today.Reached >= 2) << "both casualties were reached";
                advance(25 * 3'600);
                const auto* reputation = Reputation::Find(*scene);
                EXPECT_TRUE(reputation && reputation->Days.Num() == 1 && reputation->Memory.Runs > 0) << "midnight closed the day";
            }

            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& GuestsTrace()
        {
            static const GameTrace s_Trace = RecordGuestsTrace<false>();
            return s_Trace;
        }

        const GameTrace& PatrolTrace()
        {
            static const GameTrace s_Trace = RecordGuestsTrace<true>();
            return s_Trace;
        }

        GameReplayReport Replay(const GameTrace& trace, const GameReplayOptions& options = {}, void (*prepare)(Scene&) = nullptr)
        {
            std::string error;
            auto scene = CreateGameTraceScene(trace, &error);
            EXPECT_TRUE(scene) << error;
            if (!scene)
                return {};
            if (prepare)
                prepare(*scene);
            auto report = ReplayGameTrace(*scene, trace, options);
            scene->OnRuntimeStop();
            return report;
        }

        std::string Describe(const GameReplayReport& report)
        {
            return GameReplayReportToJson(report).dump(2);
        }
    } // namespace

    TEST(KestrelReplay, TheFoundationTraceHoldsWhatCannotBeRegenerated)
    {
        const auto& trace = FoundationTrace();
        ASSERT_FALSE(trace.Commands.empty());
        EXPECT_EQ(trace.Module, "Kestrel");
        EXPECT_FALSE(trace.BuildId.empty());
        EXPECT_FALSE(trace.ContentFingerprint.empty());
        EXPECT_EQ(trace.Initial.at("kind"), "fixture");
        EXPECT_EQ(trace.Seeds.at("world_seed"), std::to_string(kSeed));
        EXPECT_TRUE(trace.Seeds.at("domains").contains(std::string(RngDomainName(RngDomain::Weather))));
        EXPECT_EQ(trace.Pacing.at("step_budget_microseconds"), 8000);
        EXPECT_TRUE(trace.ExternalInputs.empty());

        // Commands, not internal events: exactly what was submitted, in order, at
        // simulated instants that never decrease, including the refused hut.
        ASSERT_EQ(trace.Commands.size(), 10u);
        EXPECT_EQ(trace.Commands[0].Name, Construction::kPlace);
        EXPECT_TRUE(trace.Commands[0].Applied);
        EXPECT_FALSE(trace.Commands[1].Applied);
        EXPECT_FALSE(trace.Commands[1].Reason.empty());
        EXPECT_EQ(trace.Commands[0].Point, trace.Commands[1].Point);
        bool pausedPoint = false;
        for (sizet i = 1; i < trace.Commands.size(); ++i)
        {
            EXPECT_GE(trace.Commands[i].Instant, trace.Commands[i - 1].Instant);
            pausedPoint = pausedPoint || !trace.Commands[i].Stepped;
        }
        EXPECT_TRUE(pausedPoint) << "the engine pause's command point is recorded as one no step followed";

        // Checkpoints by simulated instant: the start, every hour reached, the end.
        ASSERT_GE(trace.Checkpoints.size(), 6u);
        EXPECT_EQ(trace.Checkpoints.front().Instant, 0u);
        EXPECT_EQ(trace.Checkpoints.front().AfterSequence, 0u);
        EXPECT_EQ(trace.Checkpoints.back().AfterSequence, trace.Commands.size());
        EXPECT_FALSE(trace.Checkpoints.back().Parts.empty());
    }

    // Research commands are journalled like every other command: the refused
    // second T-bar is in the trace with its reason, and replay reaches every
    // checkpoint (the invariance suite below runs it under every variant).
    TEST(KestrelReplay, TheResearchTraceJournalsResearchAndReplaysToTheSameDigest)
    {
        const auto& trace = ResearchTrace();
        ASSERT_EQ(trace.Commands.size(), 7u);
        EXPECT_EQ(trace.Initial.at("kind"), "save");
        EXPECT_EQ(trace.Commands[0].Name, Research::kResearchCommand);
        EXPECT_TRUE(trace.Commands[0].Applied);
        EXPECT_FALSE(trace.Commands[1].Applied);
        EXPECT_NE(trace.Commands[1].Reason.find("already researched"), std::string::npos) << trace.Commands[1].Reason;
        EXPECT_TRUE(trace.Commands[2].Applied) << "the ski school researched";
        EXPECT_TRUE(trace.Commands[3].Applied) << "and then built: " << trace.Commands[3].Reason;
        EXPECT_TRUE(trace.Commands[6].Applied) << trace.Commands[6].Reason;
        const auto report = Replay(trace);
        ASSERT_TRUE(report.Matched) << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
    }

    TEST(KestrelReplay, ATraceRoundTripsThroughItsFileAndText)
    {
        const auto& trace = FoundationTrace();
        const auto path = FreshTempDir("KestrelReplay.RoundTrip") / "foundation.olotrace.json";
        std::string error;
        ASSERT_TRUE(SaveGameTrace(path, trace, &error)) << error;
        const auto loaded = LoadGameTrace(path, &error);
        ASSERT_TRUE(loaded) << error;
        EXPECT_EQ(GameTraceToJson(*loaded), GameTraceToJson(trace));
        const auto fromBlob = GameTraceFromBlob(GameTraceToBlob(trace), &error);
        ASSERT_TRUE(fromBlob) << error;
        EXPECT_EQ(GameTraceToJson(*fromBlob), GameTraceToJson(trace));
        EXPECT_EQ(Replay(*loaded).CheckpointsCompared, trace.Checkpoints.size());
    }

    TEST(KestrelReplay, ReplayReachesEveryRecordedCheckpoint)
    {
        const auto& trace = FoundationTrace();
        const auto report = Replay(trace);
        ASSERT_TRUE(report.Matched) << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
        EXPECT_EQ(report.CommandsInjected, trace.Commands.size());
        EXPECT_TRUE(report.SameBuild);
        EXPECT_TRUE(report.SameContent);
        // The trace as OloServer reads it (run_headless.py replays it there).
        RecordProperty("replay_trace", GameTraceToBlob(trace));
        RecordProperty("replay_checkpoints", std::to_string(trace.Checkpoints.size()));
    }

    // A trace that starts from a loaded save-game: what the editor's and the
    // server's `trace start` record mid-play.
    TEST(KestrelReplay, ATraceStartingFromASaveGameReplays)
    {
        const auto trace = RecordFoundationTrace(true);
        ASSERT_EQ(trace.Initial.at("kind"), "save");
        const auto report = Replay(trace);
        ASSERT_TRUE(report.Matched) << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
        RecordProperty("replay_trace_save", GameTraceToBlob(trace));
        RecordProperty("replay_checkpoints_save", std::to_string(trace.Checkpoints.size()));
    }

    TEST(KestrelFeedback, ReporterConsumesGameplayKeyEdges)
    {
        Input::EndScriptTick();
        Input::OnKeyAction(Key::Space, true);
        EXPECT_TRUE(Input::WasKeyPressedSinceScriptTick(Key::Space));
        {
            const ScopedGameplayInputCapture reporter;
            Input::OnKeyAction(Key::Space, true);
            EXPECT_FALSE(Input::WasKeyPressedSinceScriptTick(Key::Space));
        }
        EXPECT_FALSE(Input::WasKeyPressedSinceScriptTick(Key::Space));
        Input::OnKeyAction(Key::Space, true);
        EXPECT_TRUE(Input::WasKeyPressedSinceScriptTick(Key::Space));
        Input::EndScriptTick();
    }

    TEST(KestrelFeedback, UnicodeBlankTextDoesNotEnterTheQueue)
    {
        const FeedbackClient client(FreshTempDir("KestrelFeedback.BlankText") / "queue", {});
        const FeedbackReport report{
            .Category = "positive",
            .Text = "\xc2\xa0",
            .Build = "test-build",
            .Content = "test-fingerprint",
            .Attachments = {},
        };
        EXPECT_EQ(client.Submit(report).Code, FeedbackResultCode::InvalidReport);
        EXPECT_EQ(client.Count(), 0);
    }

    TEST(KestrelFeedback, PersistsReviewedTraceAndRetriesOverVerifiedHttps)
    {
        const auto& trace = FoundationTrace();
        const auto blob = GameTraceToBlob(trace);
        auto bytes = Ref<FeedbackBytes>::Create();
        bytes->Data.Append(reinterpret_cast<const u8*>(blob.data()), static_cast<i32>(blob.size()));
        auto report = FeedbackReport{
            .Category = "positive",
            .Text = "Synthetic feedback fixture",
            .Build = FString(trace.BuildId),
            .Content = FString(trace.ContentFingerprint),
            .Attachments = {
                { "trace", bytes, true, true },
                { "log", bytes, false, true } },
            .DiagnosticsConsented = true,
        };
        const auto directory = FreshTempDir("KestrelFeedback.OfflineRetry") / "queue";
        const FeedbackClient offline(directory, {});
        const auto queued = offline.Submit(report);
        ASSERT_EQ(queued.Code, FeedbackResultCode::Queued) << *queued.Message;
        EXPECT_EQ(queued.Pending, 1);
        // A loop, not std::ranges::find_if: a temporary directory_iterator is an rvalue range, so
        // find_if returns std::ranges::dangling, which libstdc++ refuses to dereference.
        const auto firstJson = [](const std::filesystem::path& queueDirectory) -> std::filesystem::path
        {
            for (const auto& file : std::filesystem::directory_iterator(queueDirectory))
            {
                if (file.path().extension() == ".json")
                    return file.path();
            }
            return {};
        };
        const auto entry = firstJson(directory);
        ASSERT_FALSE(entry.empty());
        std::ifstream pending(entry, std::ios::binary);
        const auto wire = Json::parse(pending);
        pending.close();
        ASSERT_EQ(wire["attachments"].size(), 1u);
        EXPECT_EQ(wire["attachments"][0]["kind"], "trace");

        report.DiagnosticsConsented = false;
        const auto withoutDiagnostics = FreshTempDir("KestrelFeedback.WithoutDiagnostics") / "queue";
        ASSERT_EQ(FeedbackClient(withoutDiagnostics, {}).Submit(report).Code, FeedbackResultCode::Queued);
        const auto strippedEntry = firstJson(withoutDiagnostics);
        ASSERT_FALSE(strippedEntry.empty());
        std::ifstream stripped(strippedEntry, std::ios::binary);
        EXPECT_TRUE(Json::parse(stripped)["attachments"].empty());

        const auto origin = Env::Get("OLO_FEEDBACK_TEST_ORIGIN");
        const auto ca = Env::Get("OLO_FEEDBACK_TEST_CA");
        if (!origin || !ca)
            return; // The fixture driver runs this same case with the two live HTTPS checks.
        const FeedbackClient untrusted(directory, { FString(*origin), {} });
        EXPECT_EQ(untrusted.Retry().Code, FeedbackResultCode::Queued);
        EXPECT_EQ(untrusted.Count(), 1);
        const FeedbackClient online(directory, { FString(*origin), *ca });
        const auto delivered = online.Retry();
        ASSERT_EQ(delivered.Code, FeedbackResultCode::Delivered) << *delivered.Message;
        EXPECT_EQ(online.Count(), 0);

        report.Attachments[0].Kind = "unknown";
        report.DiagnosticsConsented = true;
        const auto rejected = online.Submit(report);
        EXPECT_EQ(rejected.Code, FeedbackResultCode::InvalidReport) << *rejected.Message;
        EXPECT_EQ(online.Count(), 0);
    }

    // The negative control: a divergence injected before one checkpoint is
    // reported at that checkpoint, naming the RNG domain and the section.
    TEST(KestrelReplay, AnInjectedDivergenceNamesTheCheckpointAndTheRngDomain)
    {
        const auto& trace = FoundationTrace();
        ASSERT_GE(trace.Checkpoints.size(), 4u);
        const u64 at = trace.Checkpoints[2].Instant;
        GameReplayOptions options;
        options.BeforeCheckpoint = [at](Scene& scene, const GameTraceCheckpoint& checkpoint)
        {
            if (checkpoint.Instant == at)
                (void)Simulation::Rng(scene, RngDomain::Lifts).NextU32();
        };
        const auto report = Replay(trace, options);
        ASSERT_FALSE(report.Matched);
        ASSERT_TRUE(report.Mismatch);
        EXPECT_EQ(report.Mismatch->Kind, "digest");
        ASSERT_TRUE(report.Mismatch->Checkpoint);
        EXPECT_EQ(*report.Mismatch->Checkpoint, 2u);
        EXPECT_EQ(report.Mismatch->Instant, at);
        const std::vector<std::string> expected{ "Kestrel.Simulation", "rng:" + std::string(RngDomainName(RngDomain::Lifts)) };
        EXPECT_EQ(report.Mismatch->DifferingParts, expected) << Describe(report);
        EXPECT_NE(report.Mismatch->Message.find(std::string(RngDomainName(RngDomain::Lifts))), std::string::npos);

        // A subsystem without a random stream is named by its section.
        options.BeforeCheckpoint = [at](Scene& scene, const GameTraceCheckpoint& checkpoint)
        {
            if (checkpoint.Instant == at)
                scene.GetEntityByUUID(OloEngine::UUID(kProbe0)).GetComponent<KestrelProbeComponent>().Accumulated += 1.0f;
        };
        const auto probe = Replay(trace, options);
        ASSERT_TRUE(probe.Mismatch);
        EXPECT_EQ(probe.Mismatch->DifferingParts, std::vector<std::string>{ "Kestrel.Probe" }) << Describe(probe);
    }

    TEST(KestrelReplay, ACommandThatGetsAnotherVerdictIsTheDivergence)
    {
        auto trace = FoundationTrace();
        // The probe rate command, now outside the rate's range: refused at submit.
        auto& command = trace.Commands[2];
        ASSERT_EQ(command.Name, Probe::kSetRateCommand);
        const SetProbeRateCommand invalid{ kProbe0, 5000.0f, 0 };
        const auto bytes = std::as_bytes(std::span(&invalid, 1));
        for (sizet i = 0; i < bytes.size(); ++i)
            command.Payload[static_cast<i32>(i)] = std::to_integer<u8>(bytes[i]);
        const auto report = Replay(trace);
        ASSERT_TRUE(report.Mismatch);
        EXPECT_EQ(report.Mismatch->Kind, "command_verdict");
        EXPECT_EQ(report.Mismatch->CommandSequence, std::optional<u64>(3));
    }

    TEST(KestrelReplay, AnotherBuildReplaysAsBestEffortAndSaysSo)
    {
        auto trace = FoundationTrace();
        trace.BuildId = "0.0.0+0000000000";
        const auto report = Replay(trace);
        EXPECT_TRUE(report.Matched) << Describe(report);
        EXPECT_FALSE(report.SameBuild);
        EXPECT_NE(GameReplayReportToJson(report).at("equality").get<std::string>().find("best effort"), std::string::npos);

        auto document = GameTraceToJson(FoundationTrace());
        document["format_version"] = GameTrace::kFormatVersion + 1;
        std::string error;
        EXPECT_FALSE(GameTraceFromBlob(document.dump(), &error));
        EXPECT_NE(error.find("format_version"), std::string::npos) << error;
    }

    TEST(KestrelReplay, AReplayRefusesARecordedSceneAndASpeedTheClockDoesNotHave)
    {
        const auto& trace = FoundationTrace();
        std::string error;
        auto scene = CreateGameTraceScene(trace, &error);
        ASSERT_TRUE(scene) << error;
        // Level 0 is a pause, and past the watch speed there is none: neither can replay.
        for (const u32 level : { 0u, Clock::kWatchSpeed + 1 })
        {
            GameReplayOptions options;
            options.Pace = GameReplayPace::Level;
            options.Level = level;
            const auto report = ReplayGameTrace(*scene, trace, options);
            ASSERT_TRUE(report.Mismatch);
            EXPECT_EQ(report.Mismatch->Kind, "unsupported") << level;
            EXPECT_EQ(report.EngineSteps, 0u);
        }
        // A recorder on the scene would lose the commands the replay injects.
        const auto recorder = GameTraceRecorder::Start(*scene, {}, &error);
        ASSERT_TRUE(recorder) << error;
        const auto report = ReplayGameTrace(*scene, trace);
        ASSERT_TRUE(report.Mismatch);
        EXPECT_EQ(report.Mismatch->Kind, "unsupported");
        EXPECT_NE(report.Mismatch->Message.find("recorded"), std::string::npos) << report.Mismatch->Message;
        scene->OnRuntimeStop();
    }

    // A world that stops has ended: the next runtime start is a new world, and a
    // recorder of the old one stops watching.
    TEST(KestrelWorld, AStoppedRuntimeStartsANewWorldAndDropsItsRecorder)
    {
        auto scene = PrepareGameFixtureScene(FoundationFixture(), FoundationConfiguration(), kSeed);
        scene->OnRuntimeStart();
        std::string error;
        ASSERT_TRUE(GameTraceRecorder::Start(*scene, {}, &error)) << error;
        ASSERT_TRUE(scene->FindGameState()->WorldPrepared);
        scene->OnRuntimeStop();
        EXPECT_FALSE(scene->FindGameState()->WorldPrepared);
        EXPECT_FALSE(GameTraceRecorder::Find(*scene));
        EXPECT_FALSE(scene->FindGameState()->AfterStep);
        EXPECT_FALSE(scene->FindGameState()->Commands.HasObserver());
        scene->OnRuntimeStart();
        EXPECT_TRUE(scene->FindGameState()->WorldPrepared);
        scene->OnRuntimeStop();
    }

    namespace
    {
        // Records a fresh weather world from before its first instant: its start
        // events are delivered by a zero-length step at second 0, and the weather's
        // first day draws from the Weather stream then. A reseed applied before or
        // after them must replay on the same side (issue #1849, review of #2005).
        enum class Reseed
        {
            None,
            BeforeStartEvents,
            AfterStartEvents
        };

        GameTrace RecordTheFirstInstant(Reseed reseed)
        {
            const auto fixture = LoadDocument("cp0-weather.json");
            const Json configuration = { { "id", "first-instant" }, { "engine_steps", 1 }, { "stress", false }, { "data", { { "population", 1u }, { "probe_rate_percent", 100u } } } };
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            GameTraceRecorder::Options options;
            options.Initial = GameFixtureTraceInitial(fixture, configuration, kSeed);
            options.CheckpointInterval = kSecondsPerDay;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
                return {};
            const ReseedFutureUncertaintyCommand command{ 77, RngDomainBit(RngDomain::Weather), 0 };
            if (reseed == Reseed::BeforeStartEvents)
                Submit(*scene, Simulation::kReseedCommand, command);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(Clock::Now(*scene), 0u) << "a zero-length step delivers the start events without moving time";
            if (reseed == Reseed::AfterStartEvents)
            {
                Submit(*scene, Simulation::kReseedCommand, command);
                scene->OnUpdateRuntime(Timestep{ 0.0f });
            }
            for (u32 i = 0; i < 5; ++i)
                scene->OnUpdateRuntime(Timestep{ kFixedStep });
            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }
    } // namespace

    // Checkpoints and commands at one simulated second keep their order around the
    // world's start events: the phase within the instant tells them apart.
    TEST(KestrelReplay, TheFirstInstantKeepsCommandsAndCheckpointsOnTheirSideOfTheStartEvents)
    {
        for (const auto reseed : { Reseed::None, Reseed::BeforeStartEvents, Reseed::AfterStartEvents })
        {
            SCOPED_TRACE(static_cast<int>(reseed));
            const auto trace = RecordTheFirstInstant(reseed);
            ASSERT_GE(trace.Checkpoints.size(), 2u);
            EXPECT_EQ(trace.Checkpoints[0].Phase, 0u);
            EXPECT_EQ(trace.Checkpoints.back().Phase, 1u);
            if (reseed != Reseed::None)
            {
                ASSERT_EQ(trace.Commands.size(), 1u);
                EXPECT_EQ(trace.Commands[0].Instant, 0u);
                EXPECT_EQ(trace.Commands[0].Phase, reseed == Reseed::BeforeStartEvents ? 0u : 1u);
            }
            const auto report = Replay(trace);
            EXPECT_TRUE(report.Matched) << Describe(report);
            EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
        }
    }

    // A fixture that names a scene replays the scene as it was recorded, not the
    // file as it is today.
    TEST(KestrelReplay, AFixtureTraceCarriesTheSceneItWasRecordedFrom)
    {
        const auto fixture = LoadDocument("cp0-start.json");
        const auto configuration = LoadDocument("cp0-start-batch.json").at("configurations").at(0);
        auto initial = GameFixtureTraceInitial(fixture, configuration, kSeed);
        ASSERT_TRUE(initial.contains("scene_yaml"));
        auto& yaml = initial.at("scene_yaml").get_ref<std::string&>();
        const auto tag = yaml.find("Prototype Massif");
        ASSERT_NE(tag, std::string::npos);
        yaml.replace(tag, std::string_view("Prototype Massif").size(), "Recorded Massif");

        GameTrace trace;
        trace.Module = "Kestrel";
        trace.Initial = initial;
        std::string error;
        auto scene = CreateGameTraceScene(trace, &error);
        ASSERT_TRUE(scene) << error;
        const auto terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(173'000'000'000'003ull));
        ASSERT_TRUE(terrain);
        EXPECT_EQ(terrain->GetComponent<TagComponent>().Tag, "Recorded Massif");
        scene->OnRuntimeStop();
    }

    TEST(KestrelReplay, ARecorderRefusesAnInitialStateItsTraceCouldNotReplay)
    {
        auto scene = PrepareGameFixtureScene(FoundationFixture(), FoundationConfiguration(), kSeed);
        scene->OnRuntimeStart();
        GameTraceRecorder::Options options;
        options.Initial = { { "kind", "fixture" } };
        std::string error;
        EXPECT_FALSE(GameTraceRecorder::Start(*scene, options, &error));
        EXPECT_NE(error.find("fixture"), std::string::npos) << error;
        EXPECT_FALSE(GameTraceRecorder::Find(*scene));
        scene->OnRuntimeStop();
    }

    // ── The foundation invariance suite ─────────────────────────────────────

    namespace
    {
        GameTrace RecordSnowTrace()
        {
            const auto fixture = LoadDocument("cp0-start-january.json");
            const auto configuration = LoadDocument("cp0-start-batch.json").at("configurations").at(0);
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            auto* weather = Weather::Find(*scene);
            if (!weather || !Snow::Find(*scene))
            {
                ADD_FAILURE() << "The Slice Valley fixture needs weather and snow";
                scene->OnRuntimeStop();
                return {};
            }
            // Record from a checkpoint inside a storm. Include a split and
            // compacted snow in the initial state, before recording commands.
            auto& day = weather->Today;
            day.Station = day.Summit = { -7.0f, 60.0f, 8.0f, 0.85f, 0.95f, 2, 15.0f };
            day.PrecipitationHours = 6;
            day.PrecipitationStartHour = 0;
            u32 frame = 0;
            const auto advance = [&](u64 second)
            {
                Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
                while (Clock::Now(*scene) < second && frame < 1000)
                    EditorFrame(*scene, frame++);
                EXPECT_EQ(Clock::Now(*scene), second);
            };
            advance(3600);
            EXPECT_TRUE(Snow::RecordTraffic(*scene, { Snow::kResolution / 2 - 2, Snow::kResolution / 2, 120, 25, 1 }));
            const i64 before = Snow::Find(*scene)->Grid.IntegratedMass();
            EXPECT_GT(before, 0);
            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            if (!recorder)
            {
                ADD_FAILURE() << error;
                scene->OnRuntimeStop();
                return {};
            }
            advance(7200);
            advance(10800);
            EXPECT_GT(Snow::Find(*scene)->Grid.IntegratedMass(), before);
            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& SnowTrace()
        {
            static const GameTrace s_Trace = RecordSnowTrace();
            return s_Trace;
        }

        // Economy (#1751): pass pricing (day and season), G-03 daily demand without
        // manual arrival overrides, a loan drawn and partially repaid, January's
        // atomic month close charging loan interest, and returning satisfied guests
        // crossing midnight into February 1.
        GameTrace RecordEconomyTrace()
        {
            const auto fixture = FoundationFixture();
            const auto configuration = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
            scene->OnRuntimeStart();
            Clock::Find(*scene)->StepBudgetMicroseconds = 8000;
            EXPECT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);

            u32 frame = 0;
            auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                    EditorFrame(*scene, frame++);
            };
            auto advance = [&](u64 target)
            {
                Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
                for (u32 i = 0; i < 20'000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
                    frames(1);
            };

            using namespace PisteNetwork;
            std::map<Id, Point> at;
            auto node = [&](Id id, i32 x, i32 z, NodeKind kind)
            {
                at[id] = { x, z };
                Submit(*scene, kEditNode, Node{ id, { x, z }, kind });
            };
            std::vector<PisteEdit> pistes;
            auto run = [&](Id id, Id from, Id to, u32 travel, std::string_view rating)
            {
                CorridorEdit corridor;
                corridor.Edge = { id, from, to, travel, 100, 0 };
                corridor.SampleCount = 3;
                corridor.Samples[0] = { at[from], 90'000, 3'000 };
                corridor.Samples[1] = { { (at[from].X + at[to].X) / 2 + static_cast<i32>(id % 5) * 1'000, (at[from].Z + at[to].Z) / 2 }, 80'000, 3'000 };
                corridor.Samples[2] = { at[to], 70'000, 3'000 };
                Submit(*scene, kEditCorridor, corridor);
                PisteEdit piste;
                piste.Key = id;
                piste.SegmentCount = 1;
                piste.Segments[0] = id;
                const std::string name = std::format("EconRun {}", id);
                std::copy_n(name.data(), name.size(), piste.Name.data());
                std::copy_n(rating.data(), rating.size(), piste.Advertised.data());
                std::copy_n(rating.data(), rating.size(), piste.Assessed.data());
                std::copy_n(rating.data(), rating.size(), piste.Current.data());
                pistes.push_back(piste);
            };

            Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            Submit(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            frames(2);
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.rope_tow", 60.0f, 20.0f, 200.0f));
            Submit(*scene, Construction::kPlace, LiftLine(*scene, "kestrel.lift.t_bar", 90.0f, 20.0f, 220.0f));
            Submit(*scene, Construction::kPlace, Hut(30.0f, 30.0f));
            frames(2);
            const auto* site = Construction::Find(*scene);
            if (!site || site->Records.Num() != 3)
            {
                ADD_FAILURE() << "Expected 3 construction records in Economy trace";
                scene->OnRuntimeStop();
                return {};
            }
            const u64 tow = site->Records[0].Id;
            const u64 tBar = site->Records[1].Id;
            const u64 hut = site->Records[2].Id;
            for (const u64 object : { tow, tBar })
                Submit(*scene, Construction::kTest, Construction::ObjectCommand{ object });
            node(1, 0, 0, NodeKind::Access);
            node(10, 20'000, 10'000, NodeKind::LiftStation);
            node(11, 20'000, 90'000, NodeKind::LiftStation);
            node(20, 40'000, 10'000, NodeKind::LiftStation);
            node(21, 40'000, 90'000, NodeKind::LiftStation);
            frames(2);
            Submit(*scene, kEditLift, Link{ 501, 10, 11, 180, 100, tow });
            Submit(*scene, kEditLift, Link{ 502, 20, 21, 300, 200, tBar });
            run(601, 1, 10, 60, "kestrel.piste_rule.eu_blue");
            run(602, 10, 1, 60, "kestrel.piste_rule.eu_blue");
            run(603, 1, 20, 90, "kestrel.piste_rule.eu_blue");
            run(604, 20, 1, 90, "kestrel.piste_rule.eu_blue");
            run(605, 11, 10, 220, "kestrel.piste_rule.eu_blue");
            run(606, 11, 10, 180, "kestrel.piste_rule.eu_red");
            run(607, 21, 20, 260, "kestrel.piste_rule.eu_red");
            run(608, 21, 10, 200, "kestrel.piste_rule.eu_black");
            frames(2);
            for (const PisteEdit& piste : pistes)
                Submit(*scene, kEditPiste, piste);
            frames(6);
            for (const u64 object : { tow, tBar, hut })
                Submit(*scene, Construction::kOpen, Construction::ObjectCommand{ object });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 501, ContentRef::FromId("kestrel.lift.rope_tow"), tow, 200, 0 });
            Submit(*scene, Lifts::kRegisterCommand, Lifts::RegisterLiftCommand{ 502, ContentRef::FromId("kestrel.lift.t_bar"), tBar, 220, 0 });
            frames(2);

            // Fast-forward to January 31 08:00 and ensure Economy before starting the trace,
            // so the trace's initial checkpoint also exercises KestrelEconomyComponent save/load.
            advance(30 * kSecondsPerDay + 8 * 3'600);
            (void)Economy::Ensure(*scene);
            // And the reputation (#1860): the trace crosses a midnight with guests, at every speed.
            (void)Reputation::Ensure(*scene);
            frames(1);

            GameTraceRecorder::Options options;
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
            {
                scene->OnRuntimeStop();
                return {};
            }

            Submit(*scene, Economy::kSetDistressModeCommand, Economy::SetDistressModeCommand{ 1, 0 });
            Submit(*scene, Economy::kDrawLoanCommand, Economy::DrawLoanCommand{ ContentRef::FromId("kestrel.loan.bank_credit"), 1'200'000 });
            Submit(*scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 400 });
            Submit(*scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.season_pass"), 5'500 });
            frames(2);

            // January 31 operating day.
            advance(30 * kSecondsPerDay + 10 * 3'600);
            Submit(*scene, Economy::kSetPassPriceCommand, Economy::SetPassPriceCommand{ ContentRef::FromId("kestrel.pass.day_pass"), 700 });
            // Queue two repayments against the 1 200 000 principal in the same batch: both pass initial
            // validation, the first applies (leaving 900 000), and the second is refused in ApplyRepayLoan
            // so the recorder captures Applied == false in the trace.
            Submit(*scene, Economy::kRepayLoanCommand, Economy::RepayLoanCommand{ 1, 300'000 });
            Submit(*scene, Economy::kRepayLoanCommand, Economy::RepayLoanCommand{ 1, 1'000'000 });
            frames(2);

            // Cross January month close (charging loan interest) and midnight (returning guests) into Feb 1 11:00.
            advance(31 * kSecondsPerDay + 11 * 3'600);

            const auto* economy = Economy::Find(*scene);
            EXPECT_TRUE(economy && economy->VisitingToday > 0 && economy->ChoseNotToVisitToday > 0)
                << "demand admitted visitors while exercising the no-visit option";
            EXPECT_TRUE(economy && (economy->ReturningPool > 0 || economy->ReturningVisitorsToday > 0))
                << "satisfied January 31 guests fed the returning pool";
            const auto* reputation = Reputation::Find(*scene);
            EXPECT_TRUE(reputation && reputation->GuestsRated > 0 && reputation->Memory.Runs > 0) << "January 31 was counted";
            const auto* ledger = Ledger::Find(*scene);
            EXPECT_GT(ledger ? Ledger::MonthSummary(*ledger, Construction::kBook, { 1950, 1 }).Interest : 0, 0)
                << "January month close posted loan interest";

            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            if (trace)
            {
                bool sawAppliedRepayment = false;
                bool sawRefusedRepayment = false;
                for (const auto& cmd : trace->Commands)
                {
                    if (cmd.Name == Economy::kRepayLoanCommand)
                    {
                        if (cmd.Applied)
                            sawAppliedRepayment = true;
                        else if (cmd.Reason.find("exceeds this loan") != std::string::npos)
                            sawRefusedRepayment = true;
                    }
                }
                EXPECT_TRUE(sawAppliedRepayment) << "Economy trace must record the successful partial repayment";
                EXPECT_TRUE(sawRefusedRepayment) << "Economy trace must record the second over-principal repayment with Applied == false";
            }
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& EconomyTrace()
        {
            static const GameTrace s_Trace = RecordEconomyTrace();
            return s_Trace;
        }

        GameTrace RecordTrailTrace()
        {
            const auto fixture = FoundationFixture();
            const auto config = FoundationConfiguration();
            auto scene = PrepareGameFixtureScene(fixture, config, kSeed);
            scene->OnRuntimeStart();
            GameTraceRecorder::Options options;
            options.Initial = GameFixtureTraceInitial(fixture, config, kSeed);
            options.CheckpointInterval = kHourCheckpoints;
            std::string error;
            auto recorder = GameTraceRecorder::Start(*scene, options, &error);
            EXPECT_TRUE(recorder) << error;
            if (!recorder)
            {
                scene->OnRuntimeStop();
                return {};
            }
            PisteNetwork::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            trail.Count = 3;
            trail.Points = { PisteNetwork::Point{ 3000, 4000 }, { 3000, 9000 }, { 3000, 14000 } };
            trail.WidthsCm = { 600, 900, 1200 };
            trail.Name[0] = 'A';
            trail.QuotedCost = Construction::GetTrailPreview(*scene, trail).Cost;
            Submit(*scene, PisteNetwork::kBuildTrail, trail);
            for (u32 frame = 0; frame < 10; ++frame)
                EditorFrame(*scene, frame);
            EXPECT_TRUE(PisteNetwork::Find(*scene) && PisteNetwork::Find(*scene)->GetPistes().size() == 1);
            Submit(*scene, Construction::kUndo, Construction::ObjectCommand{});
            for (u32 frame = 10; frame < 20; ++frame)
                EditorFrame(*scene, frame);
            Submit(*scene, Construction::kRedo, Construction::ObjectCommand{});
            Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 7200, 0, 0 });
            for (u32 frame = 20; frame < 5000 && (frame < 30 || Clock::Find(*scene)->Pacing.Advancing); ++frame)
                EditorFrame(*scene, frame);
            auto trace = recorder->Finish(*scene, &error);
            EXPECT_TRUE(trace) << error;
            scene->OnRuntimeStop();
            return trace ? *trace : GameTrace{};
        }

        const GameTrace& TrailTrace()
        {
            static const GameTrace s_Trace = RecordTrailTrace();
            return s_Trace;
        }

        enum class CP1Trace
        {
            Construction,
            ConstructionSave,
            DuringTest,
            Guests,
            GuestsSave
        };

        constexpr u64 kCP1Opening = 8 * 3600 + 30 * 60;
        constexpr u64 kCP1Morning = 9 * 3600;
        constexpr u64 kCP1End = 10 * 3600;

        // Advance through the editor accumulator, checking the same published
        // reason and instant that the HUD reads. Targets leave the clock paused.
        void AdvanceCP1(Scene& scene, u32& frame, u64 target, bool stopAtOpening = false)
        {
            const u32 mask = stopAtOpening ? ClockEventBit(ClockEventClass::LiftsOpen) : 0;
            const u64 expected = stopAtOpening ? kCP1Opening : target;
            Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, mask, 0 });
            for (u32 i = 0; i < 5000 && Clock::Now(scene) < expected; ++i)
                EditorFrame(scene, frame++);
            ASSERT_EQ(Clock::Now(scene), expected);
            const auto& views = scene.GetGameState().Views;
            const auto at = views.GetColumn<u64>(Clock::kView, Clock::kViewStopAt);
            const auto reason = views.GetColumn<u32>(Clock::kView, Clock::kViewStopReason);
            ASSERT_EQ(at.size(), 1u);
            ASSERT_EQ(reason.size(), 1u);
            EXPECT_EQ(at[0], expected);
            EXPECT_EQ(reason[0], static_cast<u32>(stopAtOpening ? ClockStopReason::Event : ClockStopReason::Target));
            if (stopAtOpening)
            {
                const auto event = views.GetColumn<u32>(Clock::kView, Clock::kViewStopClass);
                ASSERT_EQ(event.size(), 1u);
                EXPECT_EQ(event[0], static_cast<u32>(ClockEventClass::LiftsOpen));
            }
        }

        // The two fixture recordings start with the empty playable mountain.
        // The save recordings enter the same sequence before construction,
        // during the two paid tests or with passengers already on the tow.
        void PlayFirstDescent(Scene& scene, CP1Trace which, const Json& initial, GameTrace& result)
        {
            const bool guests = which == CP1Trace::Guests || which == CP1Trace::GuestsSave;
            u32 frame = 0;
            std::string error;
            GameTraceRecorder::Options options;
            options.CheckpointInterval = 5 * 60;
            std::shared_ptr<GameTraceRecorder> recorder;
            auto start = [&]()
            {
                recorder = GameTraceRecorder::Start(scene, options, &error);
                ASSERT_TRUE(recorder) << error;
            };
            if (which == CP1Trace::Construction || which == CP1Trace::Guests)
            {
                options.Initial = initial;
                ASSERT_NO_FATAL_FAILURE(start());
            }
            Submit(scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
            ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, FirstDescent::kMorning));
            if (which == CP1Trace::ConstructionSave)
                ASSERT_NO_FATAL_FAILURE(start());

            auto apply = [&](std::string_view name, const auto& command)
            {
                const auto receipt = Submit(scene, name, command);
                for (u32 i = 0; i < 2; ++i)
                    EditorFrame(scene, frame++);
                const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
                ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
            };
            ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(scene)));
            const auto* site = Construction::Find(scene);
            ASSERT_TRUE(site);
            ASSERT_EQ(site->Records.Num(), 1);
            const auto built = LiftTool::FindBuilt(scene, site->Records[0].Id);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(scene, *built)));
            ASSERT_EQ(site->Records.Num(), 2);
            const std::array objects{ built->Record, site->Records[1].Id };
            {
                const u64 id = built->Record;
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ id }));
                // This refusal occurs at submission, before the journal's command point.
                const auto early = scene.GetGameState().Commands.Submit(scene, Construction::kOpen, Construction::ObjectCommand{ id });
                EXPECT_FALSE(early.Accepted);
                EXPECT_NE(early.Reason.find("has not finished its test"), std::string::npos);
            }
            ASSERT_EQ(Clock::Now(scene), FirstDescent::kMorning);
            if (which == CP1Trace::DuringTest)
                ASSERT_NO_FATAL_FAILURE(start());
            ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, FirstDescent::kMorning + site->TestDurationSeconds));
            for (const u64 id : objects)
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ id }));

            ASSERT_NO_FATAL_FAILURE(apply(Snow::kSetGrooming, Snow::GroomingCommand{ objects[1], Snow::Priority::First }));

            if (guests)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, kCP1Morning, true));
                ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, kCP1Morning));
                const auto* lifts = Lifts::Find(scene);
                ASSERT_TRUE(lifts);
                const auto* tow = Lifts::FindLift(*lifts, built->Segment);
                ASSERT_TRUE(tow);
                // At a low arrival rate a minute can pass without a rider.
                while (tow->OnLine() == 0 && Clock::Now(scene) < kCP1Morning + 15 * 60)
                {
                    ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, Clock::Now(scene) + 60));
                }
                ASSERT_GT(tow->OnLine(), 0u);
                if (which == CP1Trace::GuestsSave)
                    ASSERT_NO_FATAL_FAILURE(start());
                const u64 pausedAt = Clock::Now(scene);
                // At speed 1 the two editor frames are shorter than a tick.
                // Cancel the advance with the player's pause command.
                ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ kCP1End, 0, 1 }));
                ASSERT_NO_FATAL_FAILURE(apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
                EXPECT_EQ(Clock::Find(scene)->Pacing.LastStop.Reason, ClockStopReason::Cancelled);
                EXPECT_EQ(Clock::Now(scene), pausedAt);
                ASSERT_NO_FATAL_FAILURE(apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 4, 0 }));
                for (u32 i = 0; i < 10; ++i)
                    EditorFrame(scene, frame++);
                EXPECT_GT(Clock::Now(scene), pausedAt);
                ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, kCP1End));
                const auto* visitors = Guests::Find(scene);
                ASSERT_TRUE(visitors);
                EXPECT_TRUE(visitors->Sources.IsEmpty());
                EXPECT_GT(visitors->ArrivedToday, 0u);
                EXPECT_GT(visitors->RidesToday, 0u);
                EXPECT_GT(visitors->RunsToday, 0u);
                EXPECT_TRUE(std::ranges::any_of(visitors->Present, [&](const Guests::Guest& guest)
                                                { return guest.Home == built->Bottom && guest.Rides >= 2 && guest.Runs > 0; }))
                    << "a visitor returned to the base and rode again";
                if (which == CP1Trace::Guests)
                {
                    // The only piste closes with guests on the tow and on the way down (#2294).
                    ASSERT_NO_FATAL_FAILURE(apply(PisteHours::kSetCommand, PisteHours::SetCommand{ objects[1], PisteHours::kFollowsLifts, 10 * 60 + 15 }));
                    ASSERT_NO_FATAL_FAILURE(AdvanceCP1(scene, frame, kCP1End + 45 * 60));
                    EXPECT_GT(visitors->LeftToday[static_cast<u32>(Guests::Departure::PistesEarly)], 0u) << "nobody noticed";
                }
            }
            ASSERT_TRUE(recorder);
            auto trace = recorder->Finish(scene, &error);
            ASSERT_TRUE(trace) << error;
            result = std::move(*trace);
        }

        template<CP1Trace Which>
        const GameTrace& FirstDescentTrace()
        {
            static const GameTrace s_Trace = []
            {
                const auto fixture = WithAutumnSnow(LoadDocument("cp0-start-january.json"));
                const auto config = LoadDocument("cp0-start-batch.json").at("configurations").at(0);
                auto scene = PrepareGameFixtureScene(fixture, config, kSeed);
                const SceneSession session(*scene);
                GameTrace trace;
                PlayFirstDescent(*scene, Which, GameFixtureTraceInitial(fixture, config, kSeed), trace);
                return trace;
            }();
            return s_Trace;
        }

        struct InvarianceScenario
        {
            const char* Name;
            const GameTrace& (*Trace)();
            bool FirstDescent = false;
            bool ExpectGuests = false;
        };

        // Later systems add themselves here (see the file comment).
        const InvarianceScenario kScenarios[] = {
            { "Foundation", &FoundationTrace },
            { "Research", &ResearchTrace },
            { "Lifts", &LiftsTrace },
            { "Guests", &GuestsTrace, false, true },
            { "Patrol", &PatrolTrace, false, true },
            { "Snowpack", &SnowTrace },
            { "Trail", &TrailTrace },
            { "Economy", &EconomyTrace },
            { "CP1Construction", &FirstDescentTrace<CP1Trace::Construction>, true },
            { "CP1ConstructionSave", &FirstDescentTrace<CP1Trace::ConstructionSave>, true },
            { "CP1Guests", &FirstDescentTrace<CP1Trace::Guests>, true, true },
            { "CP1GuestsSave", &FirstDescentTrace<CP1Trace::GuestsSave>, true, true },
        };

        struct InvarianceVariant
        {
            const char* Name;
            GameReplayPace Pace = GameReplayPace::AsFastAsPossible;
            u32 Level = 0;
            std::optional<u32> StepBudgetMicroseconds;
            bool MovingCamera = false;
            std::optional<QualityPreset> Preset;
            bool EditorSteps = false;
            // Guests on screen (#1863): the crowd presentation runs every frame.
            bool GuestCrowd = false;
            // The Guests overlay (#1861) placed on the terrain and taken off again, over and
            // over, with everything the HUD reads of it, and the list of problems (#2177) open.
            bool GuestFlow = false;
            // Real seconds an engine step.
            f32 StepSeconds = 1.0f / 60.0f;
        };

        // Every speed (1 to Clock::kMaxSpeed, and the watch speed), every way of pacing that must not matter.
        // The numbered speeds in steps of a tenth of a second: at speed 1's ten simulated seconds a
        // real one (#2283), a trace of days in frames of 1/60 s would be half a million a day.
        const InvarianceVariant kVariants[] = {
            { "Headless" },
            { .Name = "Speed1", .Pace = GameReplayPace::Level, .Level = 1, .StepSeconds = 0.1f },
            { .Name = "Speed2", .Pace = GameReplayPace::Level, .Level = 2, .StepSeconds = 0.1f },
            { .Name = "Speed3", .Pace = GameReplayPace::Level, .Level = 3, .StepSeconds = 0.1f },
            { .Name = "Speed4", .Pace = GameReplayPace::Level, .Level = 4, .StepSeconds = 0.1f },
            { .Name = "SpeedMax", .Pace = GameReplayPace::Level, .Level = Clock::kMaxSpeed, .StepSeconds = 0.1f },
            // With people on screen, who look two ticks ahead of the clock (#2182). At its one
            // simulated second a real one, a trace of days would be millions of display frames.
            { "WatchSpeed", GameReplayPace::Level, Clock::kWatchSpeed, std::nullopt, false, std::nullopt, false, true, false, 4.0f },
            { "RecordedPacing", GameReplayPace::Own },
            { "Budget0", GameReplayPace::AsFastAsPossible, 0, 0u },
            { "Budget1us", GameReplayPace::AsFastAsPossible, 0, 1u },
            { "Budget8000us", GameReplayPace::AsFastAsPossible, 0, 8000u },
            { "MovingCamera", GameReplayPace::AsFastAsPossible, 0, std::nullopt, true },
            { "PresetLow", GameReplayPace::AsFastAsPossible, 0, std::nullopt, false, QualityPreset::Low },
            { "PresetUltra", GameReplayPace::AsFastAsPossible, 0, std::nullopt, false, QualityPreset::Ultra },
            { "EditorFixedStep", GameReplayPace::AsFastAsPossible, 0, std::nullopt, false, std::nullopt, true },
            { "GuestCrowd", GameReplayPace::AsFastAsPossible, 0, std::nullopt, false, std::nullopt, false, true },
            { "GuestCrowdMovingCamera", GameReplayPace::AsFastAsPossible, 0, std::nullopt, true, std::nullopt, false, true },
            { "GuestFlow", GameReplayPace::AsFastAsPossible, 0, std::nullopt, false, std::nullopt, false, false, true },
            { "GuestFlowSpeed1MovingCamera", GameReplayPace::Level, 1, std::nullopt, true, std::nullopt, false, false, true, 0.1f },
        };

        // What a placed overlay projects, without a renderer to make one.
        class OverlayTextureStandIn final : public Texture2D
        {
          public:
            const TextureSpecification& GetSpecification() const override
            {
                return m_Specification;
            }
            u32 GetWidth() const override
            {
                return 1;
            }
            u32 GetHeight() const override
            {
                return 1;
            }
            u32 GetRendererID() const override
            {
                return 0;
            }
            RHI::ResourceHandle GetRHIHandle() const override
            {
                return {};
            }
            std::string_view GetPath() const override
            {
                return {};
            }
            void SetData(void*, u32) override {}
            void Invalidate(std::string_view, u32, u32, const void*, u32) override {}
            void Bind(u32) const override {}
            bool IsLoaded() const override
            {
                return true;
            }
            bool HasAlphaChannel() const override
            {
                return true;
            }
            bool GetData(TArray64<u8>&, u32) const override
            {
                return false;
            }
            AssetType GetAssetType() const override
            {
                return AssetType::Texture2D;
            }
            void SubImage(u32, u32, u32, u32, const void*, u32) override {}
            u32 GetMipLevelCount() const override
            {
                return 1;
            }
            bool RegenerateMips() override
            {
                return true;
            }
            void SetAlphaCoverageCutoff(f32) override {}
            f32 GetAlphaCoverageCutoff() const override
            {
                return 0.0f;
            }
            void Resize(u32, u32) override {}

          private:
            TextureSpecification m_Specification;
        };

        // The renderer's tier knobs, put back after a preset variant.
        struct ScopedPreset
        {
            RendererSettings Renderer = Renderer3D::GetRendererSettings();
            PostProcessSettings PostProcess = Renderer3D::GetPostProcessSettings();
            ~ScopedPreset()
            {
                Renderer3D::GetRendererSettings() = Renderer;
                Renderer3D::GetPostProcessSettings() = PostProcess;
            }
        };
    } // namespace

    TEST(KestrelReplay, EditorStormCheckpointForOloServer)
    {
        const auto& trace = SnowTrace();
        ASSERT_EQ(trace.Initial.at("kind"), "save");
        ASSERT_GE(trace.Checkpoints.size(), 3u);
        RecordProperty("storm_trace", GameTraceToBlob(trace));
        RecordProperty("storm_checkpoints", std::to_string(trace.Checkpoints.size()));
    }

    TEST(KestrelReplay, EditorFirstDescentTracesForOloServer)
    {
        for (const auto& scenario : kScenarios)
        {
            if (!scenario.FirstDescent)
                continue;
            SCOPED_TRACE(scenario.Name);
            const auto& trace = scenario.Trace();
            ASSERT_GE(trace.Checkpoints.size(), 2u);
            ASSERT_FALSE(trace.Commands.empty());
            EXPECT_EQ(trace.Initial.at("kind"), std::string_view(scenario.Name).ends_with("Save") ? "save" : "fixture");
            EXPECT_FALSE(trace.ContentFingerprint.empty());
            RecordProperty(scenario.Name, GameTraceToBlob(trace));
        }
    }

    TEST(KestrelSaveResume, FirstDescentDuringThePaidTestsReachesTheSameOpening)
    {
        const auto& trace = FirstDescentTrace<CP1Trace::DuringTest>();
        ASSERT_GE(trace.Checkpoints.size(), 2u);
        EXPECT_EQ(trace.Checkpoints.front().Instant, FirstDescent::kMorning);
        const auto report = Replay(trace);
        ASSERT_TRUE(report.Matched) << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
        const auto& fixture = FirstDescentTrace<CP1Trace::Construction>();
        ASSERT_FALSE(fixture.Checkpoints.empty());
        EXPECT_EQ(trace.Checkpoints.back().Instant, fixture.Checkpoints.back().Instant);
        EXPECT_EQ(trace.Checkpoints.back().Digest, fixture.Checkpoints.back().Digest);
        EXPECT_EQ(trace.Checkpoints.back().Parts, fixture.Checkpoints.back().Parts);
    }

    TEST(KestrelReplay, FirstDescentDetectsAnExtraGuestDrawAfterResume)
    {
        const auto& trace = FirstDescentTrace<CP1Trace::GuestsSave>();
        ASSERT_GE(trace.Checkpoints.size(), 2u);
        const u64 at = trace.Checkpoints[1].Instant;
        GameReplayOptions options;
        options.BeforeCheckpoint = [at](Scene& scene, const GameTraceCheckpoint& checkpoint)
        {
            if (checkpoint.Instant == at)
                (void)Simulation::Rng(scene, RngDomain::Guests).NextU32();
        };
        const auto report = Replay(trace, options);
        ASSERT_FALSE(report.Matched);
        ASSERT_TRUE(report.Mismatch);
        EXPECT_EQ(report.Mismatch->Kind, "digest");
        EXPECT_EQ(report.Mismatch->Checkpoint, 1u);
        EXPECT_EQ(report.Mismatch->Instant, at);
        const std::vector<std::string> expected{ "Kestrel.Simulation", "rng:" + std::string(RngDomainName(RngDomain::Guests)) };
        EXPECT_EQ(report.Mismatch->DifferingParts, expected) << Describe(report);
    }

    class KestrelInvariance : public ::testing::TestWithParam<std::tuple<sizet, sizet>>
    {
    };

    TEST_P(KestrelInvariance, OneTraceReachesTheSameDigestAtEveryCheckpoint)
    {
        const auto& scenario = kScenarios[std::get<0>(GetParam())];
        const auto& variant = kVariants[std::get<1>(GetParam())];
        const GameTrace& trace = scenario.Trace();
        ASSERT_FALSE(trace.Checkpoints.empty());

        std::optional<ScopedPreset> preset;
        if (variant.Preset)
        {
            preset.emplace();
            const auto tier = GetPresetSettings(*variant.Preset);
            ApplyTieringToRendererSettings(tier, Renderer3D::GetRendererSettings());
            CopyTierPPFields(tier, Renderer3D::GetPostProcessSettings());
        }

        std::string error;
        auto scene = CreateGameTraceScene(trace, &error);
        ASSERT_TRUE(scene) << error;
        if (variant.StepBudgetMicroseconds)
            Clock::Find(*scene)->StepBudgetMicroseconds = *variant.StepBudgetMicroseconds;
        if (variant.Preset)
        {
            const auto tier = GetPresetSettings(*variant.Preset);
            CopyTierPPFields(tier, scene->GetPostProcessSettings());
        }

        GameReplayOptions options;
        options.Pace = variant.Pace;
        options.Level = variant.Level;
        options.StepSeconds = variant.StepSeconds;
        if (scenario.FirstDescent)
        {
            options.BeforeCheckpoint = [](Scene& stepped, const GameTraceCheckpoint& checkpoint)
            {
                EXPECT_EQ(StateDigest::ComputeParts(stepped), checkpoint.Parts) << checkpoint.Instant;
                if (checkpoint.Instant == kCP1Opening)
                {
                    // Stop reasons are presentation state, outside the digest.
                    const auto& stop = Clock::Find(stepped)->Pacing.LastStop;
                    EXPECT_EQ(stop.At, kCP1Opening);
                    EXPECT_EQ(stop.Reason, ClockStopReason::Event);
                    EXPECT_EQ(stop.EventClass, ClockEventClass::LiftsOpen);
                }
            };
        }
        u32 frame = 0;
        if (variant.EditorSteps)
        {
            // Two half frames make one fixed step.
            options.Step = [&frame](Scene& stepped)
            {
                stepped.OnUpdateRuntimeFixed(Timestep{ kFixedStep * 0.5f }, kFixedStep);
                stepped.OnUpdateRuntimeFixed(Timestep{ kFixedStep * 0.5f }, kFixedStep);
                ++frame;
            };
        }
        if (variant.MovingCamera)
        {
            Entity camera = scene->CreateEntity("Invariance Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            options.BeforeStep = [camera, &frame](Scene&) mutable
            {
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = { static_cast<f32>(frame % 97) * 40.0f, 200.0f + static_cast<f32>(frame % 13) * 25.0f, -500.0f };
                transform.SetRotationEuler({ -0.4f, static_cast<f32>(frame % 31) * 0.2f, 0.0f });
                camera.GetComponent<CameraComponent>().Primary = (frame / 50) % 2 == 0;
                ++frame;
            };
        }
        // The guest crowd presents before every step (the editor presents once per
        // displayed frame), on top of whatever the variant already does there.
        sizet mostDrawn = 0;
        u32 lookedAhead = 0;
        if (variant.GuestCrowd)
        {
            options.BeforeStep = [before = options.BeforeStep, &mostDrawn, &lookedAhead, seconds = variant.StepSeconds](Scene& stepped)
            {
                if (before)
                    before(stepped);
                GuestCrowd::Present(stepped, seconds, false);
                lookedAhead = std::max(lookedAhead, GuestCrowd::LookAheadRuns(stepped));
                sizet drawn = 0;
                for (const auto& members : GuestCrowd::Members(stepped))
                    drawn += members.size();
                mostDrawn = std::max(mostDrawn, drawn);
            };
        }

        // Everything the overlay asks of the module: its picture and text (once in sixty
        // frames, the HUD's once a second), the text under the pointer, the lift a click
        // opens and a lift panel's queue. The picture is shown as TerrainOverlay.Show queues it
        // and hidden again two frames later, over and over: a fast replay is a few frames long.
        // Its texture is a stand-in, so the bake's pixels and the upload are not covered here.
        u32 mostRead = 0, framesOn = 0, framesOff = 0;
        if (variant.GuestFlow)
        {
            options.BeforeStep = [before = options.BeforeStep, &mostRead, &framesOn, &framesOff, texture = Ref<Texture2D>(Ref<OverlayTextureStandIn>::Create()),
                                  presentation = TerrainOverlayPresentation{}, shownOn = u64{ 0 }, frames = 0u](Scene& stepped) mutable
            {
                if (before)
                    before(stepped);
                const u32 at = frames++;
                const u32 phase = at % 4;
                const auto ground = shownOn != 0 ? stepped.TryGetEntityWithUUID(OloEngine::UUID(shownOn)) : std::nullopt;
                const bool on = ground && IsTerrainOverlayShown(stepped, *ground);
                EXPECT_EQ(on, shownOn != 0 && (phase == 1 || phase == 2)) << "frame " << at;
                ++(on ? framesOn : framesOff);

                const auto reading = GuestFlow::Read(stepped);
                mostRead = std::max(mostRead, reading.Guests);
                (void)GuestFlow::DescribeAt(stepped, reading, glm::vec3(0.0f));
                (void)GuestFlow::LiftAt(stepped, reading, glm::vec3(0.0f));
                if (!reading.Lifts.IsEmpty())
                    (void)GuestFlow::ReadLift(stepped, reading.Lifts[0].Id);
                (void)Problems::Collect(stepped);
                if (at % 60 == 0)
                {
                    if (const auto* site = Construction::Find(stepped))
                    {
                        for (const auto& record : site->Records)
                            (void)Problems::About(stepped, record.Id);
                    }
                    (void)Overlays::Revision(stepped, Overlays::Kind::Guests);
                    Overlays::Description description;
                    TerrainOverlayField field;
                    u64 terrain = 0;
                    std::string reason;
                    EXPECT_TRUE(Overlays::Describe(stepped, Overlays::Kind::Guests, description, reason)) << reason;
                    ASSERT_TRUE(Overlays::BuildField(stepped, Overlays::Kind::Guests, field, terrain, reason)) << reason;
                    shownOn = terrain;
                    presentation.Region = CropTerrainOverlay(field).Region;
                }
                if (phase % 2 == 0)
                    stepped.ScriptSetTerrainOverlay(OloEngine::UUID(shownOn), phase == 0 ? texture : nullptr, presentation);
            };
        }

        const auto report = ReplayGameTrace(*scene, trace, options);
        scene->OnRuntimeStop();
        ASSERT_TRUE(report.Matched) << scenario.Name << " / " << variant.Name << ":\n"
                                    << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace.Checkpoints.size());
        if (variant.GuestCrowd && scenario.ExpectGuests)
            EXPECT_GT(mostDrawn, 0u) << "the crowd drew guests, so the case is not vacuous";
        if (variant.Level == Clock::kWatchSpeed && scenario.ExpectGuests)
            EXPECT_GT(lookedAhead, 10u) << "the crowd was watched, tick after tick";
        if (variant.GuestFlow)
            EXPECT_GT(framesOn, 0u) << "the overlay was on the terrain";
        if (variant.GuestFlow && scenario.ExpectGuests)
        {
            EXPECT_GT(mostRead, 0u) << "the overlay read guests, so the case is not vacuous";
            EXPECT_GT(framesOff, 1u) << "and the overlay was taken off again";
        }
        RecordProperty("overlay_frames_on", std::to_string(framesOn));
        RecordProperty("checkpoints", std::to_string(report.CheckpointsCompared));
        RecordProperty("most_guests_drawn", std::to_string(mostDrawn));
        RecordProperty("engine_steps", std::to_string(report.EngineSteps));
    }

    INSTANTIATE_TEST_SUITE_P(Foundation, KestrelInvariance,
                             ::testing::Combine(::testing::Range<sizet>(0, std::size(kScenarios)), ::testing::Range<sizet>(0, std::size(kVariants))),
                             [](const ::testing::TestParamInfo<std::tuple<sizet, sizet>>& info)
                             { return std::string(kScenarios[std::get<0>(info.param)].Name) + "_" + kVariants[std::get<1>(info.param)].Name; });

    // ── One world-setup path ────────────────────────────────────────────────

    // The editor's Play and a new game open the start scene and start its
    // runtime; a fixture names the same scene. Both build the starting state
    // through NewWorld, so the worlds are the same, and stay the same.
    TEST(KestrelWorld, TheStartSceneAndAFixtureNamingItBuildTheSameWorld)
    {
        auto played = Scene::Create();
        ASSERT_TRUE(SceneSerializer(played).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        played->SetRenderingEnabled(false);
        played->PinGameContent();
        played->OnRuntimeStart();

        const auto fixture = LoadDocument("cp0-start.json");
        const auto configuration = LoadDocument("cp0-start-batch.json").at("configurations").at(0);
        auto prepared = PrepareGameFixtureScene(fixture, configuration, KestrelSimulationComponent{}.WorldSeed);
        prepared->OnRuntimeStart();

        // The starting state NewWorld built: the world entity's fixed id holds
        // the clock and the ledger, the authored site holds its capital.
        for (Scene* scene : { played.Raw(), prepared.Raw() })
        {
            const auto world = Simulation::WorldEntity(*scene);
            EXPECT_EQ(static_cast<u64>(world.GetUUID()), Simulation::kSimulationEntityId);
            EXPECT_TRUE(world.HasComponent<KestrelClockComponent>());
            EXPECT_NE(Construction::Find(*scene), nullptr);
        }
        EXPECT_EQ(StateDigest::Compute(*played), StateDigest::Compute(*prepared));
        for (u32 i = 0; i < 420; ++i) // a tick takes six seconds at the start speed
        {
            played->OnUpdateRuntime(Timestep{ kFixedStep });
            prepared->OnUpdateRuntime(Timestep{ kFixedStep });
        }
        EXPECT_GT(Clock::Now(*played), 0u);
        EXPECT_EQ(StateDigest::Compute(*played), StateDigest::Compute(*prepared));
        played->OnRuntimeStop();
        prepared->OnRuntimeStop();
    }

#ifdef OLO_PLATFORM_WINDOWS // the shell is built only there
    // What the menu opens on the one start scene (owner, 2026-12-23): a new game has a
    // reputation and a ski patrol, which hires, pays and counts; what opens without that choice
    // (the First Descent check, the benchmark) has neither. A save keeps what its game had,
    // also one from a game without them.
    TEST(KestrelWorld, ANewGameHasReputationAndPatrolAndALabAndASaveStayAsTheyWere)
    {
        using Choice = PlaytestShell::Choice;
        for (const auto [opened, both] : { std::pair{ Choice::NewGame, true }, std::pair{ Choice::None, false } })
        {
            SCOPED_TRACE(both ? "new game" : "First Descent check");
            auto scene = Scene::Create();
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / PlaytestShell::GameScene));
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            scene->OnRuntimeStart();
            // What the launcher does: the choice, then the scene. A choice whose scene was refused is over.
            PlaytestShell shell;
            shell.Chose(both ? Choice::Continue : Choice::NewGame);
            shell.SceneStarted(nullptr, true);
            shell.Chose(opened);
            shell.SceneStarted(scene.Raw(), true);
            EXPECT_EQ(Clock::Now(*scene), 0u);
            EXPECT_EQ(Reputation::Find(*scene) != nullptr, both);
            ASSERT_EQ(Patrol::Find(std::as_const(*scene)) != nullptr, both);
            if (both)
                EXPECT_TRUE(Patrol::Find(std::as_const(*scene))->AutomaticCrew);
            scene->OnUpdateRuntime(Timestep{ kFixedStep });
            EXPECT_EQ(scene->GetGameState().Views.GetRowCount(Reputation::kView), both ? 1u : 0u) << "the rating is on screen, or it is not";

            const auto save = SaveGameSerializer::CaptureSceneState(*scene);
            ASSERT_FALSE(save.empty());
            auto loaded = Scene::Create();
            loaded->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
            shell.Chose(Choice::Continue);
            shell.SceneStarted(loaded.Raw(), true);
            shell.SceneStarted(loaded.Raw(), true); // nothing chosen: a benchmark's own opening
            EXPECT_EQ(Reputation::Find(*loaded) != nullptr, both);
            EXPECT_EQ(Patrol::Find(std::as_const(*loaded)) != nullptr, both);
            EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*scene));
            scene->OnRuntimeStop();
        }
    }
#endif

    // ── Save and resume through the save file (#1755) ─────────────────────────

    namespace
    {
        // The save file the game writes: the header stamped with the active
        // module and its save version, the payload compressed.
        void WriteSaveFile(const std::filesystem::path& path, const Scene& scene, const std::vector<u8>& payload,
                           std::optional<u32> saveVersion = std::nullopt)
        {
            std::vector<u8> compressed;
            ASSERT_TRUE(SaveGameFile::Compress(payload, compressed));
            SaveGameHeader header;
            SaveGameManager::StampGameModule(header, scene);
            if (saveVersion)
                header.GameModuleSaveVersion = *saveVersion;
            header.SetCompression(SaveGameCompression::Zlib);
            header.PayloadUncompressedSize = payload.size();
            ASSERT_TRUE(SaveGameFile::Write(path, header, {}, {}, compressed));
        }

        std::vector<char> FileBytes(const std::filesystem::path& path)
        {
            std::ifstream input(path, std::ios::binary);
            return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        }
    } // namespace

    // Saved mid-run, written to a file, loaded back through the versioned header
    // and the digest check, and run on: the resumed world reaches the digest the
    // unsaved run reached at every checkpoint. The unsaved run is recorded as a
    // trace from the instant of the save (#1849's replay tooling), so the
    // comparison is by simulated instant, not by frame, and the resumed world gets
    // the same commands: research, a building, speed 5 and an advance.
    TEST(KestrelSaveResume, AMidRunSaveFileReloadsAndRunsOnToTheUnsavedRunsDigests)
    {
        const auto fixture = FoundationFixture();
        const auto configuration = FoundationConfiguration();
        auto scene = PrepareGameFixtureScene(fixture, configuration, kSeed);
        scene->OnRuntimeStart();
        Clock::Find(*scene)->StepBudgetMicroseconds = 8000;
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);
        u32 frame = 0;
        auto frames = [&](Scene& target, u32 count)
        {
            for (u32 i = 0; i < count; ++i)
                EditorFrame(target, frame++);
        };
        Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
        frames(*scene, 20);
        Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.ski_school"));
        frames(*scene, 20);
        Submit(*scene, Construction::kPlace, Hut(60.0f, 30.0f));
        frames(*scene, 20);

        // The save, written as the game writes it while the world runs, and the
        // unsaved run recorded on from the same instant.
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        const auto path = FreshTempDir("KestrelSaveResume.MidRun") / "midrun.olosave";
        ASSERT_NO_FATAL_FAILURE(WriteSaveFile(path, *scene, save));
        const auto savedDigest = StateDigest::Compute(*scene);
        GameTraceRecorder::Options options;
        options.CheckpointInterval = kHourCheckpoints;
        std::string error;
        auto recorder = GameTraceRecorder::Start(*scene, options, &error);
        ASSERT_TRUE(recorder) << error;
        auto school = Hut(30.0f, 30.0f);
        school.Definition = ContentRef::FromId("kestrel.building.ski_school");
        school.QuotedCost = GameModuleHost::GetActiveContent()->Database->Find(school.Definition)->GetInteger("Cost").value();
        Submit(*scene, Construction::kPlace, school);
        frames(*scene, 20);
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        frames(*scene, 20);
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 4 * 3600, 0, 0 });
        for (u32 i = 0; i < 5000 && (i < 2 || Clock::Find(*scene)->Pacing.Advancing); ++i)
            frames(*scene, 1);
        Submit(*scene, Research::kResearchCommand, ResearchOf("kestrel.tech.first_aid"));
        frames(*scene, 30);
        const auto trace = recorder->Finish(*scene, &error);
        ASSERT_TRUE(trace) << error;
        ASSERT_GE(trace->Checkpoints.size(), 3u) << "the unsaved run spans several checkpoints";
        scene->OnRuntimeStop();

        auto resumed = Scene::Create();
        resumed->SetRenderingEnabled(false);
        resumed->PinGameContent();
        resumed->OnRuntimeStart();
        ASSERT_EQ(SaveGameManager::LoadFile(*resumed, path), SaveLoadResult::Success);
        EXPECT_EQ(StateDigest::Compute(*resumed), savedDigest) << "the load did not restore the saved state";

        const auto report = ReplayGameTrace(*resumed, *trace, {});
        EXPECT_TRUE(report.Matched) << Describe(report);
        EXPECT_EQ(report.CheckpointsCompared, trace->Checkpoints.size());
        EXPECT_EQ(report.CommandsInjected, trace->Commands.size());
        resumed->OnRuntimeStop();
    }

#ifdef OLO_PLATFORM_WINDOWS // ResortSaves is built only there, like the shell
    // The autosave's minutes run in a pause (#2164), and a paused world is saved only once something
    // was built, changed or paid since its last save.
    class KestrelPausedAutosave : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            m_World = PrepareGameFixtureScene(FoundationFixture(), FoundationConfiguration(), kSeed);
            m_World->OnRuntimeStart();
            auto* clock = Clock::Find(*m_World);
            clock->StepBudgetMicroseconds = 8000;
            ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*m_World), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);
            Submit(*m_World, Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
            Frames(20);
            clock->Pacing.Speed = 0; // the player pauses
            Frames(5);
            m_Resort.StartNew();
            m_Resort.Loaded(*m_World); // as it was last saved
        }
        void TearDown() override
        {
            m_World->OnRuntimeStop();
        }
        void Frames(const u32 count)
        {
            for (u32 i = 0; i < count; ++i, ++m_Frame)
                EditorFrame(*m_World, m_Frame);
        }
        Ref<Scene> m_World;
        u32 m_Frame = 0;
        ResortSaves::CurrentResort m_Resort;
        ResortSaves::AutoSaveTimer m_Timer;
    };

    TEST_F(KestrelPausedAutosave, AnUntouchedPauseIsNotSaved)
    {
        const u64 now = Clock::Now(*m_World);
        Frames(60);
        ASSERT_EQ(Clock::Now(*m_World), now) << "the pause let the clock run";
        EXPECT_FALSE(m_Resort.ChangedSinceSave(*m_World));
        EXPECT_FALSE(m_Timer.Due(600.0, m_Resort.ChangedSinceSave(*m_World))) << "an untouched pause was saved";
        EXPECT_FALSE(m_Timer.Due(1.0, m_Resort.ChangedSinceSave(*m_World)));
    }

    TEST_F(KestrelPausedAutosave, BuildingInAPauseIsSavedAfterTheMinutes)
    {
        Submit(*m_World, Construction::kPlace, Hut(60.0f, 30.0f));
        Frames(20);
        ASSERT_EQ(Construction::Find(*m_World)->Records.Num(), 1) << "the hut was not built in the pause";
        EXPECT_TRUE(m_Resort.ChangedSinceSave(*m_World));
        EXPECT_FALSE(m_Timer.Due(599.0, m_Resort.ChangedSinceSave(*m_World)));
        EXPECT_TRUE(m_Timer.Due(1.0, m_Resort.ChangedSinceSave(*m_World))) << "what was built in the pause is not autosaved";
    }

    // An autosave in a running game (#2164) only reads the world: the world it was taken from runs on
    // through the same commands to the digests of a twin that was never saved.
    TEST(KestrelSaveResume, AnAutosaveLeavesTheWorldAsAnUnsavedTwinRunsOn)
    {
        const auto fixture = FoundationFixture();
        const auto configuration = FoundationConfiguration();
        std::array<Ref<Scene>, 2> worlds{ PrepareGameFixtureScene(fixture, configuration, kSeed),
                                          PrepareGameFixtureScene(fixture, configuration, kSeed) };
        Scene& saved = *worlds[0];
        Scene& unsaved = *worlds[1];
        u32 frame = 0;
        const auto both = [&](const u32 count)
        {
            for (u32 i = 0; i < count; ++i, ++frame)
            {
                EditorFrame(saved, frame);
                EditorFrame(unsaved, frame);
            }
        };
        const auto submit = [&](const auto& kind, const auto& command)
        {
            for (auto& world : worlds)
                Submit(*world, kind, command);
        };
        for (auto& world : worlds)
        {
            world->OnRuntimeStart();
            Clock::Find(*world)->StepBudgetMicroseconds = 8000;
            ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*world), Construction::kBook, { 1950, 1 }, 10'000'000), Ledger::PostingError::None);
        }
        submit(Research::kResearchCommand, ResearchOf("kestrel.tech.t_bar"));
        both(20);
        submit(Construction::kPlace, Hut(60.0f, 30.0f));
        both(20);
        const auto beforeTheSave = StateDigest::Compute(saved);
        ASSERT_EQ(StateDigest::Compute(unsaved), beforeTheSave);

        // Written as the game writes it, into a folder of the test's own.
        {
            const Ref<Project> project = Project::GetActive();
            const Ref<AssetManagerBase> assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ProjectConfig config;
            config.Name = "kestrel-autosave-digest";
            config.AssetDirectory = "Assets";
            Project::NewInMemory(FreshTempDir("KestrelSaveResume.Autosave"), config);
            std::filesystem::create_directories(SaveGameManager::GetSaveDirectory());
            ResortSaves::CurrentResort resort;
            resort.StartNew();
            ResortSaves::Notice notice;
            ResortSaves::AutoSave(saved, resort, notice);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            while (notice.Saving() && std::chrono::steady_clock::now() < deadline)
            {
                Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto written = SaveGameManager::EnumerateSaves();
            const bool unchanged = !resort.ChangedSinceSave(saved);
            Project::RestoreActive(project, assets);
            ASSERT_FALSE(notice.Saving()) << "the autosave never reported back";
            EXPECT_EQ(notice.Text(), "Autosaved.");
            ASSERT_EQ(written.size(), 1u);
            EXPECT_EQ(written[0].FilePath.stem().string(), "autosave_resort-1_0");
            EXPECT_EQ(written[0].Metadata.SlotType, SaveSlotType::AutoSave);
            EXPECT_TRUE(unchanged) << "the resort does not know that its world is saved";
        }
        EXPECT_EQ(StateDigest::Compute(saved), beforeTheSave) << "the autosave changed the world it saved";

        submit(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        for (u32 step = 0; step < 6; ++step)
        {
            both(10);
            ASSERT_EQ(StateDigest::Compute(saved), StateDigest::Compute(unsaved)) << "after " << frame << " frames";
        }
        EXPECT_NE(StateDigest::Compute(saved), beforeTheSave) << "the worlds did not run on, so they prove nothing";
        for (auto& world : worlds)
            world->OnRuntimeStop();
    }

    // What an autosave costs the frame it is taken on (#2164): the world is captured on the game
    // thread, then compressed and written in the background. A measurement for a Release build on a
    // quiet computer, not a check; the numbers belong in the PR.
    TEST(KestrelSaveResume, TheFrameOfAnAutosave)
    {
        if (!Env::IsTruthy("OLO_KESTREL_AUTOSAVE_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_AUTOSAVE_COST=1 to time an autosave's frame";
        // The game compresses and writes a save on its task workers; without them the write would run
        // inside the call and be charged to the frame.
        struct Workers
        {
            Workers()
            {
                LowLevelTasks::FScheduler::Get().StartWorkers();
            }
            ~Workers()
            {
                LowLevelTasks::FScheduler::Get().StopWorkers();
            }
            Workers(const Workers&) = delete;
            Workers& operator=(const Workers&) = delete;
        } workers;
        const auto time = [](const char* name, Scene& world)
        {
            u32 capturedEntities = 0;
            const auto state = SaveGameSerializer::CaptureSceneState(world, &capturedEntities);
            const auto guestsIn = [](Scene& scene)
            {
                const auto* guests = Guests::Find(scene);
                return guests ? static_cast<u32>(Guests::CensusOf(*guests).Present) : 0u;
            };
            const u32 present = guestsIn(world);
            u32 restoredGuests = 0;
            {
                auto restored = Scene::Create();
                restored->SetRenderingEnabled(false);
                EXPECT_TRUE(SceneSerializer(restored).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
                restored->PinGameContent();
                EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, state));
                restoredGuests = guestsIn(*restored);
            }
            ASSERT_EQ(restoredGuests, present) << name << ": the captured state lost guests";
            // The part of a save the player's frame waits for starts with the capture on the game thread.
            std::vector<f64> captures;
            for (u32 i = 0; i < 12; ++i)
            {
                const auto begin = std::chrono::steady_clock::now();
                const auto again = SaveGameSerializer::CaptureSceneState(world);
                captures.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count());
                EXPECT_EQ(again.size(), state.size()) << name << ": a capture of the same world came out another size";
            }
            const f64 firstCapture = captures.front();
            captures.erase(captures.begin());
            std::ranges::sort(captures);
            std::cout << std::format("[AutosaveCost] {}: the captured state is {} entities, {:.0f} KiB before compression; {} guests "
                                     "in it when restored; the capture {:.2f} ms median, {:.2f} ms most (first {:.2f} ms)\n",
                                     name, capturedEntities, static_cast<f64>(state.size()) / 1024.0, restoredGuests,
                                     captures[captures.size() / 2], captures.back(), firstCapture);
            // Saved as the game saves: in the game's own project, with an asset manager running, as the
            // game always has one. Without it every save reads the content definition files from disk
            // again to compare the world's content with the project's. It is set only now, so the world
            // above was built without loading a mesh.
            struct GameAssets
            {
                Ref<AssetManagerBase> Previous = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
                Ref<EditorAssetManager> Running = Ref<EditorAssetManager>::Create();
                GameAssets()
                {
                    Running->InitializeReadOnly();
                    Project::SetAssetManager(Running);
                }
                ~GameAssets()
                {
                    Running->UnloadLoadedAssets();
                    Running->Shutdown();
                    Project::RestoreActive(Project::GetActive(), Previous);
                }
                GameAssets(const GameAssets&) = delete;
                GameAssets& operator=(const GameAssets&) = delete;
            } assets;
            (void)GameModuleHost::GetActiveContent();
            ResortSaves::Notice notice;
            const auto pump = []
            {
                Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            };
            // The project's Saves folder is git-ignored, and an editor may be saving to it meanwhile. So
            // only the files of this test's own resort are removed, and a folder only if this made it
            // and nothing else is in it.
            struct OwnSaves
            {
                std::filesystem::path Folder = SaveGameManager::GetSaveDirectory();
                std::filesystem::path Reserved = Folder / "Reserved";
                bool FolderExisted = std::filesystem::exists(Folder);
                bool ReservedExisted = std::filesystem::exists(Reserved);
                // The resort's ID, once a save has succeeded: until then the number can be another game's.
                std::string Id;
                [[nodiscard]] std::vector<std::filesystem::path> Files() const
                {
                    std::vector<std::filesystem::path> files;
                    if (Id.empty())
                        return files;
                    std::error_code ec;
                    for (const char* slot : { "_0", "_1", "_2" })
                        if (auto file = SaveGameManager::GetSaveFilePath("autosave_" + Id + slot); std::filesystem::exists(file, ec))
                            files.push_back(std::move(file));
                    if (auto marker = Reserved / Id; std::filesystem::exists(marker, ec))
                        files.push_back(std::move(marker));
                    return files;
                }
                ~OwnSaves()
                {
                    std::error_code ec;
                    for (const auto& file : Files())
                    {
                        std::filesystem::remove(file, ec);
                        EXPECT_FALSE(ec) << file << " stayed: " << ec.message();
                    }
                    // remove() leaves a folder that is not empty.
                    if (!ReservedExisted)
                        std::filesystem::remove(Reserved, ec);
                    if (!FolderExisted)
                        std::filesystem::remove(Folder, ec);
                }
            } own;
            std::filesystem::create_directories(own.Folder);
            ResortSaves::CurrentResort resort;
            resort.StartNew();
            std::vector<f64> frames, whole;
            for (u32 i = 0; i < 12; ++i)
            {
                const auto begin = std::chrono::steady_clock::now();
                ResortSaves::AutoSave(world, resort, notice);
                const f64 frame = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
                // To its end, however long it takes: every save reports one, and its file must not
                // appear after the cleanup.
                while (notice.Saving())
                    pump();
                const auto took = std::chrono::steady_clock::now() - begin;
                if (!notice.Failed())
                    own.Id = resort.Id();
                ASSERT_FALSE(notice.Failed()) << name << ": " << notice.Text();
                ASSERT_LT(took, std::chrono::seconds(60)) << name << ": the save did not end within a minute";
                frames.push_back(frame);
                whole.push_back(std::chrono::duration<f64, std::milli>(took).count());
            }
            const auto written = own.Files();
            ASSERT_EQ(written.size(), 4u) << name << ": three autosaves and the resort's marker";
            std::uintmax_t bytes = 0;
            for (const auto& file : written)
                bytes = std::max(bytes, std::filesystem::file_size(file));
            // The first save also warms the caches; the rest are what a player meets.
            const std::vector<f64> first{ frames.front() };
            frames.erase(frames.begin());
            whole.erase(whole.begin());
            std::ranges::sort(frames);
            std::ranges::sort(whole);
            std::cout << std::format("[AutosaveCost] {}, {} guests, saved in the game's project: the call {:.2f} ms median, {:.2f} ms most (first save {:.2f} ms); "
                                     "until written {:.0f} ms median; {} files written, the largest save {:.0f} KiB\n",
                                     name, present, frames[frames.size() / 2], frames.back(), first.front(), whole[whole.size() / 2],
                                     written.size(), static_cast<f64>(bytes) / 1024.0);
        };

        auto start = Scene::Create();
        ASSERT_TRUE(SceneSerializer(start).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        start->SetRenderingEnabled(false);
        start->PinGameContent();
        start->PrepareNewGameWorld({});
        start->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(time("a new game in the start valley", *start));

        // The busiest world a player autosaves: the tow and its piste open at noon with more day
        // visitors than it carries. (The stress mountain is a benchmark, which never autosaves, and
        // its guests are not saved state.)
        Ref<Scene> busy;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(busy));
        CoverWithSnow(*busy);
        Clock::Find(*busy)->StepBudgetMicroseconds = 0;
        const auto advance = [&](const u64 when)
        {
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*busy, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*busy) < when; ++i)
                busy->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(*busy), when);
        };
        const auto* site = Construction::Find(*busy);
        const auto built = LiftTool::FindBuilt(*busy, site->Records[0].Id);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*busy, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*busy, Construction::kTest, Construction::ObjectCommand{ built->Record }));
        ASSERT_NO_FATAL_FAILURE(advance((Clock::Now(*busy) + site->TestDurationSeconds + 59) / 60 * 60));
        for (const u64 object : { built->Record, site->Records[1].Id })
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*busy, Construction::kOpen, Construction::ObjectCommand{ object }));
        auto& guests = Guests::Ensure(*busy);
        guests.Sources.Add({ built->Bottom, 20'000, 40, 30, 0 });
        ++guests.Revision;
        ASSERT_NO_FATAL_FAILURE(advance(12 * 3'600));
        time("the start valley's tow at noon, overrun", *busy);
    }
#endif

    // Continue in the game (#2163): the start valley, played, saved and loaded over a fresh copy of its
    // scene. The simulated snow is in the digest; what the ground is drawn with is not, and it was lost:
    // the resort came back green. So the two worlds are also compared as scene files.
    TEST(KestrelSaveResume, TheStartValleyKeepsItsSnowAndItsGround)
    {
        const auto open = []
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            // Two worlds share one script engine, which refreshes the HUD's clock in only one of them.
            for (auto [entity, script] : scene->GetAllEntitiesWith<ScriptComponent>().each())
                script.ClassName.clear();
            scene->PinGameContent();
            return scene;
        };
        const auto layers = [](Scene& scene)
        {
            std::vector<std::string> names;
            for (auto [entity, terrain] : scene.GetAllEntitiesWith<TerrainComponent>().each())
            {
                for (u32 i = 0; terrain.m_Material && i < terrain.m_Material->GetLayerCount(); ++i)
                {
                    const auto& layer = terrain.m_Material->GetLayer(i);
                    names.push_back(std::format("{} {:.2f} {:.2f} {:.2f} {}", layer.Name.ToStdString(), layer.BaseColor.r, layer.BaseColor.g,
                                                layer.BaseColor.b, layer.TilingScale));
                }
            }
            return names;
        };

        auto played = open();
        ASSERT_TRUE(played);
        SceneSession playing(*played);
        for (u32 frame = 0; frame < 60; ++frame)
            EditorFrame(*played, frame);
        ASSERT_NE(Snow::Find(*played), nullptr);
        const std::vector<std::string> expected = layers(*played);
        ASSERT_GE(expected.size(), 3u) << "the start valley is drawn without its own ground";
        ASSERT_TRUE(expected.front().starts_with("Meadow ")) << expected.front();
        const auto save = SaveGameSerializer::CaptureSceneState(*played);
        ASSERT_FALSE(save.empty());
        const auto savedDigest = StateDigest::Compute(*played);

        auto continued = open();
        ASSERT_TRUE(continued);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*continued, save));
        EXPECT_EQ(StateDigest::Compute(*continued), savedDigest) << "the simulated world, its snow included";
        EXPECT_EQ(layers(*continued), expected) << "the ground is drawn with other layers";
        // The weather fades back in after a load and the interface is built again, so the worlds run on first.
        SceneSession continuing(*continued);
        for (u32 frame = 60; frame < 360; ++frame)
        {
            EditorFrame(*played, frame);
            EditorFrame(*continued, frame);
        }
        EXPECT_EQ(StateDigest::Compute(*continued), StateDigest::Compute(*played));
        const auto written = [](const Ref<Scene>& scene)
        {
            // The dialogue window is made at run time, with new entity IDs in every world.
            const auto isId = [](std::string_view line)
            {
                line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
                for (const std::string_view key : { "- Entity: ", "ParentHandle: ", "- " })
                {
                    if (line.starts_with(key))
                        return line.find_first_not_of("0123456789", key.size()) == std::string_view::npos;
                }
                return false;
            };
            std::istringstream file(SceneSerializer(scene).SerializeToYAML());
            std::multiset<std::string> lines;
            for (std::string line; std::getline(file, line);)
            {
                // Read only while a new world starts, so a save does not carry it (KestrelWeatherComponent).
                if (!isId(line) && !line.contains("SnowFromMonth: "))
                    lines.insert(line);
            }
            return lines;
        };
        const auto kept = written(played);
        const auto found = written(continued);
        EXPECT_GT(kept.size(), 500u);
        std::vector<std::string> different;
        std::ranges::set_symmetric_difference(kept, found, std::back_inserter(different));
        EXPECT_EQ(different, std::vector<std::string>{}) << "the scene file of the loaded world";
    }

    // A save written under a KESTREL save version this build does not read is refused before
    // anything is restored (D-6: no migrations): the world keeps its digest, the
    // file is backed up byte for byte, and the message names both versions and
    // the copy. A second refusal keeps the one copy.
    TEST(KestrelSaveResume, ASaveOfAnotherSaveVersionIsRefusedBackedUpAndLeavesTheWorldAlone)
    {
        auto scene = PrepareGameFixtureScene(FoundationFixture(), FoundationConfiguration(), kSeed);
        scene->OnRuntimeStart();
        for (u32 frame = 0; frame < 10; ++frame)
            EditorFrame(*scene, frame);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        for (u32 frame = 10; frame < 20; ++frame)
            EditorFrame(*scene, frame);
        const auto before = StateDigest::Compute(*scene);
        const auto entities = scene->GetAllEntitiesWith<IDComponent>().size();

        const auto directory = FreshTempDir("KestrelSaveResume.OtherVersion");
        const auto path = directory / "other.olosave";
        for (const u32 other : { kOldestSaveVersion - 1, kSaveVersion + 1 })
        {
            SCOPED_TRACE(other);
            const auto versionPath = directory / std::to_string(other) / "other.olosave";
            std::filesystem::create_directories(versionPath.parent_path());
            ASSERT_NO_FATAL_FAILURE(WriteSaveFile(versionPath, *scene, save, other));
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                SCOPED_TRACE(attempt);
                EXPECT_EQ(SaveGameManager::LoadFile(*scene, versionPath), SaveLoadResult::UnsupportedVersion);
                EXPECT_EQ(StateDigest::Compute(*scene), before) << "a refused load changed the world";
                EXPECT_EQ(scene->GetAllEntitiesWith<IDComponent>().size(), entities);
                const auto& failure = SaveGameManager::GetLastLoadFailure();
                EXPECT_EQ(failure.Result, SaveLoadResult::UnsupportedVersion);
                ASSERT_TRUE(std::filesystem::is_regular_file(failure.Backup)) << failure.Message;
                EXPECT_EQ(failure.Backup.parent_path(), versionPath.parent_path() / "Incompatible");
                EXPECT_EQ(FileBytes(failure.Backup), FileBytes(versionPath)) << "the backup is not the refused file";
                EXPECT_NE(failure.Message.find("save version " + std::to_string(other)), std::string::npos) << failure.Message;
                EXPECT_NE(failure.Message.find(kOldestSaveVersion == kSaveVersion ? std::format("loads {})", kSaveVersion) : std::format("loads {} to {}", kOldestSaveVersion, kSaveVersion)), std::string::npos) << failure.Message;
                EXPECT_NE(failure.Message.find(failure.Backup.filename().string()), std::string::npos) << failure.Message;
            }
            EXPECT_EQ(std::distance(std::filesystem::directory_iterator(versionPath.parent_path() / "Incompatible"), std::filesystem::directory_iterator{}), 1)
                << "a second refusal of the same file made a second copy";
        }

        // Positive control: the same payload under this build's version loads.
        ASSERT_NO_FATAL_FAILURE(WriteSaveFile(path, *scene, save));
        EXPECT_EQ(SaveGameManager::LoadFile(*scene, path), SaveLoadResult::Success);
        scene->OnRuntimeStop();
    }

    // A save pinned to content the project does not offer is known from its
    // header (#1755): it is refused before its payload is read, and a save about
    // to overwrite it keeps a copy, as for another save version.
    TEST(KestrelSaveResume, ASaveOfOtherContentIsRefusedAtTheHeaderAndKeptBeforeAnOverwrite)
    {
        auto scene = PrepareGameFixtureScene(FoundationFixture(), FoundationConfiguration(), kSeed);
        scene->OnRuntimeStart();
        EditorFrame(*scene, 0);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        const auto before = StateDigest::Compute(*scene);
        const auto path = FreshTempDir("KestrelSaveResume.OtherContent") / "other.olosave";

        ASSERT_NO_FATAL_FAILURE(WriteSaveFile(path, *scene, save));
        EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(path).Copy.empty()) << "a loadable save was backed up";
        {
            // Another content fingerprint, in the header only.
            std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
            ASSERT_TRUE(file.is_open());
            u64 other = 0;
            file.seekg(static_cast<std::streamoff>(offsetof(SaveGameHeader, GameContentHash)));
            file.read(reinterpret_cast<char*>(&other), sizeof(other));
            other ^= 0x5A5A5A5Au;
            file.seekp(static_cast<std::streamoff>(offsetof(SaveGameHeader, GameContentHash)));
            file.write(reinterpret_cast<const char*>(&other), sizeof(other));
        }
        EXPECT_EQ(SaveGameManager::LoadFile(*scene, path), SaveLoadResult::UnsupportedVersion);
        EXPECT_EQ(StateDigest::Compute(*scene), before) << "a refused load changed the world";
        const auto& failure = SaveGameManager::GetLastLoadFailure();
        EXPECT_NE(failure.Message.find("game content"), std::string::npos) << failure.Message;
        const SaveBackup kept = SaveGameManager::BackUpUnloadableSave(path);
        EXPECT_FALSE(kept.Failed);
        EXPECT_EQ(kept.Copy, failure.Backup) << "the overwrite guard and the refusal disagree about the copy";

        // A newer save of the same world (same module, save version and content)
        // replacing it needs no copy: a world pinned to older content would
        // otherwise copy its previous save on every autosave.
        SaveGameHeader sameWorld;
        ASSERT_TRUE(SaveGameFile::ReadHeader(path, sameWorld));
        std::filesystem::remove_all(path.parent_path() / "Incompatible");
        EXPECT_TRUE(SaveGameManager::BackUpUnloadableSave(path, &sameWorld).Copy.empty())
            << "an older state of the same world was copied";
        SaveGameHeader current;
        SaveGameManager::StampGameModule(current, *scene);
        EXPECT_FALSE(SaveGameManager::BackUpUnloadableSave(path, &current).Copy.empty())
            << "a save on the current content replacing one on other content kept no copy";
        scene->OnRuntimeStop();
    }

    // Every save block KESTREL writes, with the version it starts with. A block
    // whose version moved changed layout, and so did the module's saves: bump
    // Kestrel::kSaveVersion (KestrelModule.h) with it and update this table. A
    // new block is a layout change too.
    TEST(KestrelSaveResume, EveryBlockVersionChangeBumpsTheKestrelSaveVersion)
    {
        constexpr u32 kUnversioned = 0;
        // v1 established the save blocks (#1755).
        // v2 changed construction to 5 and ledger to 4 (#1990).
        // v3 added guests 1 (#1745).
        // v4 added snowpack 1 (#1737).
        // v5 stores sector wind and drainage in snowpack 2 (#1737).
        // v6 adds needs, incidents and satisfaction in guests 2 (#1746).
        // v7 changed construction to 6 (#1741).
        // v8 saves named trails and join ownership in construction 7 (#1742).
        // v9 added economy 1 (#1751).
        // v10 saves the operator limit and payroll in lifts 2 (#1750).
        // v11 excludes yellow pistes in construction 8 (#2068).
        // v12 adds snow operations to snowpack 3 (#1738).
        // v13 adds the market size and business days to economy 2 (#1866).
        // v14 added signs 1 (#2186) and the seat the front of the queue missed to lifts 3 (#2191).
        // v15 adds reputation 1 (#1860), ski patrol 1 and a guest's injury states (#1857), ski
        // school 1 and guests in a lesson (#1859); guests stay 2.
        // v16 gives construction 9 its level pads (#2157).
        // v17 adds each run's snow to snowpack 4 (#2169).
        // v19 adds goals 1 (#2285); v20 the guests' way in and out to guests 3 (#2209).
        // v21 adds a guest's breaks to guests 4 and word of mouth to economy 3 (#2293).
        // v22 adds the seats in restaurants and huts to guests 5 (#2318).
        // v23 adds a lift's speed in wind and when its riders got on to lifts 4 (#1864).
        // v25 adds names 1 (#2286); 24 is another branch's.
        // v26 adds a guest's strength to guests 6 (#2358).
        // v27 adds a hut's extension to construction 10, each kitchen's meals and the stops guests came to to guests 7 (#2318).
        // v29 puts the pistes' opening hours in front of the network: piste network 3, and who left because they closed early: guests 8, reputation 2 (#2294); 28 is another branch's.
        const std::map<std::string, u32> pinned = {
            { "KestrelClockComponent", 3 },
            { "KestrelConstructionComponent", 10 },
            { "KestrelEconomyComponent", 3 },
            { "KestrelGeoReferenceComponent", kUnversioned },
            { "KestrelGoalsComponent", 1 },
            { "KestrelGuestsComponent", 8 },
            { "KestrelLedgerComponent", 4 },
            { "KestrelLiftsComponent", 4 },
            { "KestrelNamesComponent", 1 },
            { "KestrelPatrolComponent", 1 },
            { "KestrelPisteNetworkComponent", 3 },
            { "KestrelProbeComponent", 2 },
            { "KestrelReputationComponent", 2 },
            { "KestrelResearchComponent", 1 },
            { "KestrelSignEditsComponent", 1 },
            { "KestrelSimulationComponent", 2 },
            { "KestrelSkiSchoolComponent", 1 },
            { "KestrelSnowpackComponent", 4 },
            { "KestrelWeatherComponent", 2 },
        };
        ASSERT_EQ(kSaveVersion, 29u) << "a bump: update the table above with the blocks that changed, then this line";
        ASSERT_EQ(GameModuleHost::GetActive()->GetSaveVersion(), kSaveVersion);

        std::map<std::string, u32> found;
        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            if (!info.SerializeSaveGame)
                continue;
            const auto component = info.MakeDefault();
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            writer.ArIsSaveGame = true;
            info.SerializeSaveGame(writer, component.get());
            ASSERT_FALSE(writer.IsError()) << info.Name;
            ASSERT_GE(bytes.size(), sizeof(u32)) << info.Name;
            const auto it = pinned.find(info.Name);
            ASSERT_NE(it, pinned.end()) << info.Name << " is a new save block: bump Kestrel::kSaveVersion and add it here";
            u32 version = 0;
            std::memcpy(&version, bytes.data(), sizeof(version));
            if (it->second != kUnversioned)
                EXPECT_EQ(version, it->second) << info.Name << "'s block version moved: bump Kestrel::kSaveVersion and this table";
            found.emplace(info.Name, it->second);
        }
        EXPECT_EQ(found.size(), pinned.size()) << "a pinned block is no longer saved: bump Kestrel::kSaveVersion and drop it";
    }
} // namespace Kestrel::Tests
