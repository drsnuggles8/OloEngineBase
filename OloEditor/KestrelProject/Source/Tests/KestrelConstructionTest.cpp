// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;

    namespace
    {
        constexpr u64 kTerrainId = 18501001;
        constexpr u64 kSiteId = 18501002;
        constexpr Ledger::LedgerMonth kFirstMonth{ 1950, 1 };

        KestrelConstructionComponent& CreateConstructionSite(Scene& scene)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            terrain.AddComponent<TerrainComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 10'000;
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.Speed1Rate = 60;
            clock.Speed5Rate = 240;
            clock.State.Now = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            return site;
        }

        KestrelConstructionComponent& SetupConstructionSite(Scene& scene)
        {
            auto& site = CreateConstructionSite(scene);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            return site;
        }

        C::PlacementCommand Request(f32 x = 30.0f, std::string_view id = "kestrel.building.hut")
        {
            C::PlacementCommand command;
            command.X = x;
            command.Z = 30.0f;
            const auto content = GameModuleHost::GetActiveContent();
            EXPECT_TRUE(content->Database) << content->Reason.ToStdString();
            if (content->Database)
            {
                command.Definition = ContentRef::FromId(id);
                const auto* definition = content->Database->Find(command.Definition);
                EXPECT_NE(definition, nullptr) << id;
                if (definition)
                    command.QuotedCost = definition->GetInteger("Cost").value();
            }
            return command;
        }

        template<typename T>
        GameCommandReceipt Submit(Scene& scene, std::string_view command, const T& payload)
        {
            return scene.GetGameState().Commands.Submit(scene, command, payload);
        }

        template<typename T>
        void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        Ledger::Money Cash(const Scene& scene)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, C::kBook) : nullptr;
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, Ledger::Account::Cash) : -1;
        }

        void ExpectRefusal(Scene& scene, std::string_view command, u64 id, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, C::ObjectCommand{ id });
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        void AdvanceTo(Scene& scene, u64 when, u32 speed = 5)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, speed });
            for (int i = 0; i < 10 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }
    } // namespace

    using KestrelConstruction = KestrelSceneTest;

    TEST_F(KestrelConstruction, AStalePriceRefusesTheStableDefinition)
    {
        SetupConstructionSite(*m_Scene);
        auto command = Request();
        ++command.QuotedCost;
        const auto before = StateDigest::Compute(*m_Scene);
        const auto stale = Submit(*m_Scene, C::kPlace, command);
        EXPECT_FALSE(stale.Accepted);
        EXPECT_NE(stale.Reason.find("price changed"), std::string::npos) << stale.Reason;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);

        --command.QuotedCost;
        Apply(*m_Scene, C::kPlace, command);
    }

    TEST_F(KestrelConstruction, LifecycleAndClosuresKeepFirstOpeningAndTestExpense)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_EQ(Cash(*m_Scene), 10'000);
        Apply(*m_Scene, C::kPlace, Request());
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Red);
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(Cash(*m_Scene), 9750);
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 9740);
        const auto test = C::QueryAvailability(*m_Scene, 1);
        ASSERT_TRUE(test);
        EXPECT_EQ(test->Status, C::Lifecycle::Yellow);
        EXPECT_FALSE(test->AcceptsOrdinaryGuests());
        EXPECT_FALSE(test->AllowsPassengerRevenue());
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, kFirstMonth).OperatingExpenses, 10);
        ExpectRefusal(*m_Scene, C::kOpen, 1, "Complete the test run");
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 9990) << "test expense stays posted after a full construction refund";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->AcceptsOrdinaryGuests());
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->AllowsPassengerRevenue());
        const auto openState = StateDigest::Compute(*m_Scene);
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ 1, C::Daily | C::Weather | C::Safety });
        auto closed = C::QueryAvailability(*m_Scene, 1);
        EXPECT_NE(StateDigest::Compute(*m_Scene), openState);
        EXPECT_EQ(closed->Status, C::Lifecycle::Green);
        EXPECT_TRUE(closed->EverOpened);
        EXPECT_FALSE(closed->AcceptsOrdinaryGuests());
        EXPECT_FALSE(closed->AllowsPassengerRevenue());
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ 1, 0 });
        EXPECT_EQ(StateDigest::Compute(*m_Scene), openState);
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 1 });
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has opened");
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has opened");

        auto replacement = Request(30, "kestrel.building.ticket_office");
        replacement.Object = 1;
        const u64 oldAsset = site.Buildings[0].Asset;
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        Apply(*m_Scene, C::kModify, replacement);
        EXPECT_EQ(Cash(*m_Scene), 9270);
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Red);
        EXPECT_NE(site.Buildings[0].Asset, oldAsset);
        EXPECT_EQ(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, oldAsset), nullptr);
        site.RecoveryBasisPoints = 5000;
        terrain->GetComponent<TransformComponent>().Translation.y = 8.0f;
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 9470) << "225 recovery and a 25 demolition expense";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ExpectRefusal(*m_Scene, C::kDemolish, 1, "unavailable");
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, NetworkSnapshotTracksBoundConstructionAndOperatingWindows)
    {
        using namespace PisteNetwork;
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());

        constexpr u64 object = 1;
        Apply(*m_Scene, kEditNode, Node{ 1, { 0, 0 }, NodeKind::LiftStation });
        Apply(*m_Scene, kEditNode, Node{ 2, { 0, 1000 }, NodeKind::LiftStation, object });
        Apply(*m_Scene, kEditNode, Node{ 3, { 0, 2000 }, NodeKind::LiftStation, 42 });
        Apply(*m_Scene, kEditLift, Link{ 10, 1, 2, 30, 20, object });

        const auto* network = PisteNetwork::Find(*m_Scene);
        ASSERT_NE(network, nullptr);
        const RouteRequest request{ 1, 2, 60 };
        const AvailabilityProvider operations = [](ElementKind kind, Id id)
        {
            return kind == ElementKind::Segment && id == 10 ? OperatingWindow{ Availability::Open, 90 } : OperatingWindow{};
        };
        auto snapshot = MakeAvailabilitySnapshot(*m_Scene, *network, operations);
        EXPECT_EQ(snapshot(ElementKind::Node, 1).State, Availability::Open);
        EXPECT_EQ(snapshot(ElementKind::Node, 2).State, Availability::Closed);
        EXPECT_EQ(snapshot(ElementKind::Node, 3).State, Availability::Closed);
        EXPECT_FALSE(network->FindArrival(request, snapshot));

        Apply(*m_Scene, C::kTest, C::ObjectCommand{ object });
        snapshot = MakeAvailabilitySnapshot(*m_Scene, *network, operations);
        EXPECT_EQ(snapshot(ElementKind::Segment, 10).State, Availability::TestRun);
        EXPECT_FALSE(network->FindPath(request, snapshot));

        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ object });
        const auto open = MakeAvailabilitySnapshot(*m_Scene, *network, operations);
        ASSERT_EQ(network->FindArrival(request, open), 90u);
        EXPECT_FALSE(network->FindArrival(request)) << "bound elements require an availability snapshot";
        EXPECT_EQ(network->FindStranded(std::array<Id, 1>{ 1 }, 2, 60, 90).Num(), 1);
        EXPECT_EQ(network->FindArrival(request, MakeAvailabilitySnapshot(*m_Scene, *network)), 90u);
        EXPECT_FALSE(network->FindArrival({ 1, 2, 61 }, open));

        const auto savedDigest = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        const auto* restoredNetwork = PisteNetwork::Find(*restored);
        ASSERT_NE(restoredNetwork, nullptr);
        EXPECT_EQ(restoredNetwork->GetNodes().at(2).ConstructionObject, object);
        EXPECT_EQ(restoredNetwork->GetGraph().Segments.at(10).ConstructionObject, object);
        EXPECT_EQ(restoredNetwork->FindArrival(request, MakeAvailabilitySnapshot(*restored, *restoredNetwork, operations)), 90u);
        EXPECT_EQ(StateDigest::Compute(*restored), savedDigest);

        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ object, C::Daily });
        EXPECT_FALSE(network->FindArrival(request, MakeAvailabilitySnapshot(*m_Scene, *network, operations)));
        EXPECT_EQ(network->FindArrival(request, open), 90u) << "an existing snapshot keeps its original windows";
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ object, 0 });
        const AvailabilityProvider closedByOperations = [](ElementKind kind, Id id)
        {
            return kind == ElementKind::Segment && id == 10 ? OperatingWindow{ Availability::Closed } : OperatingWindow{};
        };
        EXPECT_FALSE(network->FindArrival(request, MakeAvailabilitySnapshot(*m_Scene, *network, closedByOperations)));
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ object });
        EXPECT_FALSE(network->FindArrival(request, MakeAvailabilitySnapshot(*m_Scene, *network)));
    }

    TEST_F(KestrelConstruction, PlacementSamplesTheWholeFootprintInTheParcelsFrame)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        auto& transform = terrain->GetComponent<TransformComponent>();
        transform.Translation = { 128.0f, 5.0f, 0.0f };
        transform.SetRotationEuler({ 0.0f, glm::radians(-90.0f), 0.0f });
        transform.Scale = { 2.0f, 1.0f, 0.5f };
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto outside = Submit(*m_Scene, C::kPlace, Request(127.0f));
        EXPECT_FALSE(outside.Accepted);
        EXPECT_NE(outside.Reason.find("leaves the construction parcel"), std::string::npos) << outside.Reason;
        Apply(*m_Scene, C::kPlace, Request(108.0f));
        ASSERT_EQ(site.Buildings.Num(), 1);
        EXPECT_FLOAT_EQ(site.Buildings[0].Center.y, 7.0f);
    }

    TEST_F(KestrelConstruction, UndoChecksDependentsLandRightsAndRecordedEffects)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        auto dependent = Request(60);
        for (const auto& [uses, reason] : { std::pair{ C::SiteUse{ 1, 0, 0 }, "depends on" },
                                            std::pair{ C::SiteUse{ 0, 1, 0 }, "terrain effect" },
                                            std::pair{ C::SiteUse{ 0, 0, 1 }, "forest effect" } })
        {
            dependent.Uses = uses;
            Apply(*m_Scene, C::kPlace, dependent);
            ExpectRefusal(*m_Scene, C::kUndo, 1, reason);
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        }
        site.RightHolder = 2;
        ExpectRefusal(*m_Scene, C::kUndo, 1, "rights reservations");
        site.RightHolder = 1;
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        const auto beforeTerrainMove = StateDigest::Compute(*m_Scene);
        terrain->GetComponent<TransformComponent>().Translation.y = 5.0f;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), beforeTerrainMove);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "differs from the terrain pinned");
        terrain->GetComponent<TransformComponent>().Translation.y = 0.0f;
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 10'000);
    }

    TEST_F(KestrelConstruction, EveryPlacementStageCanFailWithoutPublishingChanges)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        auto candidate = Request(60);
        candidate.Uses = { 1, 1, 1 };
        const auto before = StateDigest::Compute(*m_Scene);
        const auto postings = Ledger::Find(*m_Scene)->PostingCount;
        for (const auto stage : { C::FailureAt::Dependencies, C::FailureAt::Rights, C::FailureAt::Land, C::FailureAt::Terrain,
                                  C::FailureAt::Forest, C::FailureAt::Money })
        {
            SCOPED_TRACE(static_cast<int>(stage));
            const auto verdict = C::Place(*m_Scene, candidate, stage);
            EXPECT_FALSE(verdict.Accepted);
            EXPECT_NE(verdict.Reason.find("Injected"), std::string::npos) << verdict.Reason;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
            EXPECT_EQ(Ledger::Find(*m_Scene)->PostingCount, postings);
            EXPECT_EQ(Cash(*m_Scene), 9750);
        }
        Apply(*m_Scene, C::kPlace, candidate);
        EXPECT_EQ(Cash(*m_Scene), 9500);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, AuthoredInteriorTerrainCellsAffectPlacementValidation)
    {
        CreateConstructionSite(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(entity);
        auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto path = FreshTempDir("AuthoredInteriorTerrain") / "height.pgm";
        // A one-metre grid. The changed sample is inside the restaurant's
        // footprint and beyond the original centre and corner stencils.
        constexpr i32 resolution = 257;
        std::vector<char> heights(resolution * resolution, 0);
        heights[32 * resolution + 34] = 50;
        {
            std::ofstream file(path, std::ios::binary);
            file << "P5\n257 257\n255\n";
            file.write(heights.data(), static_cast<std::streamsize>(heights.size()));
        }
        terrain.m_HeightmapPath = path.string();
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto restaurant = Request(30, "kestrel.building.restaurant");
        const auto steep = Submit(*m_Scene, C::kPlace, restaurant);
        EXPECT_FALSE(steep.Accepted);
        EXPECT_NE(steep.Reason.find("too steep"), std::string::npos) << steep.Reason;
        EXPECT_EQ(Cash(*m_Scene), 10'000);

        terrain.m_HeightmapPath.clear();
        const auto changed = Submit(*m_Scene, C::kPlace, restaurant);
        EXPECT_FALSE(changed.Accepted);
        EXPECT_NE(changed.Reason.find("differs from the terrain pinned"), std::string::npos) << changed.Reason;
        auto flat = Scene::Create();
        flat->SetRenderingEnabled(false);
        SetupConstructionSite(*flat);
        Apply(*flat, C::kPlace, restaurant);
        EXPECT_EQ(Cash(*flat), 8400);
    }

    TEST_F(KestrelConstruction, ASelectedCorrectionCanPassAnOpenedBuildingInHistory)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(30));
        Apply(*m_Scene, C::kPlace, Request(60));
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 2 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 2 });
        ExpectRefusal(*m_Scene, C::kUndo, 2, "has opened");

        // Ctrl+Z names the selected building when a placement tool is inactive.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 2));
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 2)->EverOpened);
        EXPECT_EQ(Cash(*m_Scene), 9740);
    }

    TEST_F(KestrelConstruction, CheckpointKeepsThePinnedTerrainAfterAnAuthoredRecipeChange)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(entity);
        auto& terrain = entity->GetComponent<TerrainComponent>();
        terrain.m_ProceduralEnabled = true;
        terrain.m_ProceduralResolution = 32;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_TRUE(site.TerrainFingerprint);
        const auto first = StateDigest::Compute(*m_Scene);
        terrain.m_ProceduralLacunarity = 1.5f;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), first);

        auto fresh = Scene::Create();
        fresh->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*fresh, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        ASSERT_NE(C::Find(*fresh), nullptr);
        EXPECT_EQ(C::Find(*fresh)->TerrainFingerprint, site.TerrainFingerprint);
        EXPECT_EQ(StateDigest::Compute(*fresh), first);
        const auto refusal = Submit(*fresh, C::kPlace, Request());
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("differs from the terrain pinned"), std::string::npos) << refusal.Reason;
    }

    TEST_F(KestrelConstruction, CheckpointsBeforeAndAfterStartPreserveRotatedTerrainPlacement)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        terrain->GetComponent<TransformComponent>().SetRotation(glm::quat(glm::vec3{ 0.0f, 0.03f, 0.0f }));

        const auto beforeStart = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto early = Scene::Create();
        early->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*early, beforeStart));
        ASSERT_NE(C::Find(*early), nullptr);
        EXPECT_FALSE(C::Find(*early)->GroundInitialized);
        early->OnUpdateRuntime(Timestep{ 0.0f });
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_TRUE(site.TerrainFingerprint);
        EXPECT_EQ(C::Find(*early)->TerrainFingerprint, site.TerrainFingerprint);

        const auto afterStart = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto late = Scene::Create();
        late->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*late, afterStart));
        for (auto scene : { early, late, m_Scene })
            Apply(*scene, C::kPlace, Request());
        EXPECT_EQ(StateDigest::Compute(*early), StateDigest::Compute(*m_Scene));
        EXPECT_EQ(StateDigest::Compute(*late), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelConstruction, AuthoredTerrainWithNonPortableShapingRequiresABake)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        auto& source = terrain->GetComponent<TerrainComponent>();
        source.m_ProceduralEnabled = true;
        source.m_HeightShaping.HeightExponent = 1.5f;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_FALSE(site.TerrainFingerprint);
        const auto refusal = Submit(*m_Scene, C::kPlace, Request());
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("Bake the procedural construction terrain"), std::string::npos) << refusal.Reason;
    }

    TEST_F(KestrelConstruction, CameraOriginRebaseKeepsTerrainAndRecordedCoordinates)
    {
        CreateConstructionSite(*m_Scene);
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        terrain->GetComponent<TransformComponent>().Translation = { 0.1f, 0.2f, 0.3f };
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto before = StateDigest::Compute(*m_Scene);
        const auto checkpoint = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto control = Scene::Create();
        control->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*control, checkpoint));

        const glm::vec3 shift{ -4096.0f, 256.0f, 2048.0f };
        m_Scene->RebaseOrigin(shift);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        auto rebased = Scene::Create();
        rebased->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*rebased, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        EXPECT_FLOAT_EQ(rebased->GetWorldOrigin().x, -shift.x);
        EXPECT_EQ(StateDigest::Compute(*rebased), before);

        const auto command = Request();
        for (auto scene : { control, m_Scene, rebased })
            Apply(*scene, C::kPlace, command);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*control));
        EXPECT_EQ(StateDigest::Compute(*rebased), StateDigest::Compute(*control));

        m_Scene->RebaseOrigin(-shift);
        rebased->RebaseOrigin(-shift);
        const auto second = Request(60.0f);
        for (auto scene : { control, m_Scene, rebased })
            Apply(*scene, C::kPlace, second);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*control));
        EXPECT_EQ(StateDigest::Compute(*rebased), StateDigest::Compute(*control));
    }

    TEST_F(KestrelConstruction, HeadlessParcelCacheDetectsSameSizeSameTimestampReplacement)
    {
        CreateConstructionSite(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(entity);
        auto& terrain = entity->GetComponent<TerrainComponent>();
        const auto path = FreshTempDir("HeadlessParcelCache") / "height.pgm";
        const auto writeHeightmap = [&](u8 peak)
        {
            std::ofstream file(path, std::ios::binary);
            const std::array<u8, 4> samples{ 0, 0, 0, peak };
            file << "P5\n2 2\n255\n";
            file.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(samples.size()));
        };
        writeHeightmap(0);
        terrain.m_HeightmapPath = path.string();
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto timestamp = std::filesystem::last_write_time(path);
        const auto size = std::filesystem::file_size(path);
        const auto original = StateDigest::Compute(*m_Scene);

        writeHeightmap(128);
        std::filesystem::last_write_time(path, timestamp);
        ASSERT_EQ(std::filesystem::file_size(path), size);
        ASSERT_EQ(std::filesystem::last_write_time(path), timestamp);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), original);
        const auto refusal = Submit(*m_Scene, C::kPlace, Request());
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("differs from the terrain pinned"), std::string::npos) << refusal.Reason;
    }

    TEST_F(KestrelConstruction, GpuDirtyTerrainDoesNotAffectTheDigestOrQuoting)
    {
        SetupConstructionSite(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(entity);
        auto& terrain = entity->GetComponent<TerrainComponent>();
        Apply(*m_Scene, C::kPlace, Request(30));
        const auto placed = StateDigest::Compute(*m_Scene);
        TArray<f32> heights;
        heights.Init(1.0f, 4);
        terrain.m_TerrainData = TerrainData::FromCPUHeights(2, std::move(heights));
        terrain.m_TerrainData->MarkGPUModified();
        EXPECT_EQ(StateDigest::Compute(*m_Scene), placed);
        Apply(*m_Scene, C::kPlace, Request(60));
        EXPECT_FALSE(terrain.m_TerrainData->HasCurrentCPUHeights());
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 10'000);
    }

    TEST_F(KestrelConstruction, DemolitionDropsDependentRedoEntriesAndKeepsIndependentOnes)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(30));
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        auto dependent = Request(60);
        dependent.Uses.Support = 1;
        Apply(*m_Scene, C::kPlace, dependent);
        dependent = Request(90);
        dependent.Uses.TerrainSource = 2;
        Apply(*m_Scene, C::kPlace, dependent);
        Apply(*m_Scene, C::kPlace, Request(120));
        for (u64 id : { 4u, 3u, 2u })
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ id });
        ASSERT_EQ(site.Redo.Num(), 3);

        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        ASSERT_EQ(site.Redo.Num(), 1);
        EXPECT_EQ(site.Redo.Last(), 4u);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 4));
        EXPECT_EQ(site.Buildings.Num(), 1);
        EXPECT_EQ(Cash(*m_Scene), 9465);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, AFailedLedgerPostingIsARefusedCommandAndLeavesTheWorldUnchanged)
    {
        SetupConstructionSite(*m_Scene);
        auto& ledger = *Ledger::Find(*m_Scene);
        ASSERT_EQ(Ledger::Capitalize(ledger, C::kBook, kFirstMonth, C::kFirstAsset, 1), Ledger::PostingError::None);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto receipt = Submit(*m_Scene, C::kPlace, Request());
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        RunFrames(1, 0.0f);
        const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(receipt.Id);
        EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
        EXPECT_FALSE(outcome.Reason.empty());
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        EXPECT_EQ(Cash(*m_Scene), 9999);
    }

    TEST_F(KestrelConstruction, AQueuedPlacementIsRevalidatedAndRefundRatesAreBounded)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto candidate = Request();
        const auto first = Submit(*m_Scene, C::kPlace, candidate);
        const auto second = Submit(*m_Scene, C::kPlace, candidate);
        ASSERT_TRUE(first.Accepted && second.Accepted);
        RunFrames(1, 0.0f);
        const auto& queue = m_Scene->GetGameState().Commands;
        EXPECT_EQ(queue.GetOutcome(first.Id).Status, GameCommandStatus::Applied);
        const auto blocked = queue.GetOutcome(second.Id);
        EXPECT_EQ(blocked.Status, GameCommandStatus::Refused);
        EXPECT_NE(blocked.Reason.find("overlaps"), std::string::npos) << blocked.Reason;
        EXPECT_EQ(Cash(*m_Scene), 9750);

        site.RefundBasisPoints = 10'001;
        ExpectRefusal(*m_Scene, C::kUndo, 1, "outside their supported range");
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty()) << "An invalid rate must fail before staging a checkpoint";
        site.RefundBasisPoints = 0;
        EXPECT_FALSE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty());
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 9750);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, PaidChangesRollBackTheRetirementWhenTheSecondPostingFails)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        const u64 originalAsset = site.Buildings[0].Asset;
        auto& ledger = *Ledger::Find(*m_Scene);
        const auto requireRollback = [&](std::string_view command, const auto& request, Ledger::PostingError error)
        {
            const auto before = StateDigest::Compute(*m_Scene);
            const auto receipt = Submit(*m_Scene, command, request);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            RunFrames(1, 0.0f);
            const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(receipt.Id);
            EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
            EXPECT_EQ(outcome.Reason, Ledger::Describe(error));
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
            EXPECT_NE(Ledger::FindAsset(ledger, C::kBook, originalAsset), nullptr);
            EXPECT_EQ(Ledger::CheckInvariants(ledger), "");
        };

        ASSERT_EQ(Ledger::Capitalize(ledger, C::kBook, kFirstMonth, site.NextAsset, 1), Ledger::PostingError::None);
        auto replacement = Request(30, "kestrel.building.ticket_office");
        replacement.Object = 1;
        requireRollback(C::kModify, replacement, Ledger::PostingError::DuplicateAsset);

        constexpr Ledger::LedgerMonth february{ 1950, 2 };
        constexpr auto moneyMax = std::numeric_limits<Ledger::Money>::max();
        ASSERT_EQ(Ledger::RecordExpense(ledger, C::kBook, february, Ledger::ExpenseCategory::OtherExpense, moneyMax - site.TestCost),
                  Ledger::PostingError::None);
        ASSERT_EQ(Ledger::DrawLoan(ledger, C::kBook, february, moneyMax - 1000), Ledger::PostingError::None);
        requireRollback(C::kDemolish, C::ObjectCommand{ 1 }, Ledger::PostingError::Overflow);
    }

    TEST_F(KestrelConstruction, RefundUsesActualPaymentAndRedoUsesPinnedPricesAndRights)
    {
        const auto temp = FreshTempDir("ConstructionPrices");
        std::filesystem::create_directories(temp / "Assets");
        std::ofstream(temp / "Kestrel.oloproj") << "Project:\n  Name: Kestrel test\n  GameModule: Kestrel\n  AssetDirectory: Assets\n"
                                                   "  StartScene: \"\"\n  ScriptModulePath: \"\"\n";
        struct RestoreProject
        {
            Ref<Project> Active = Project::GetActive();
            Ref<AssetManagerBase> Assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ~RestoreProject()
            {
                Project::RestoreActive(Active, Assets);
            }
        } restore;
        ASSERT_TRUE(Project::Load(temp / "Kestrel.oloproj"));
        const auto price = [&](i64 amount)
        {
            std::ofstream(temp / "Assets" / "Hut.olocontent") << "Definitions:\n  - Type: Building\n    Id: kestrel.building.hut\n    SchemaVersion: 1\n"
                                                                 "    Name: Hut\n    MenuOrder: 1\n    Size: [7, 4, 7]\n    Cost: "
                                                              << amount << '\n';
        };
        price(251);
        auto playing = Scene::Create();
        playing->SetRenderingEnabled(false);
        auto& site = SetupConstructionSite(*playing);
        site.RefundBasisPoints = 5000;
        const auto original = Request();
        ASSERT_NO_FATAL_FAILURE(Apply(*playing, C::kPlace, original));
        EXPECT_EQ(Cash(*playing), 9749);

        price(1500);
        auto stale = original;
        stale.X = 60.0f;
        const auto* validator = GameModuleHost::GetActive()->FindCommand(C::kPlace);
        ASSERT_NE(validator, nullptr);
        EXPECT_TRUE(validator->Validate(*playing, &stale).Accepted);
        auto newWorld = Scene::Create();
        newWorld->SetRenderingEnabled(false);
        SetupConstructionSite(*newWorld);
        const auto refusal = Submit(*newWorld, C::kPlace, stale);
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("price changed"), std::string::npos) << refusal.Reason;
        ASSERT_NO_FATAL_FAILURE(Apply(*newWorld, C::kPlace, Request(60.0f)));
        EXPECT_EQ(Cash(*newWorld), 8500);

        Apply(*playing, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*playing), 9874) << "the half-rate refund rounds down from the paid price";
        ExpectRefusal(*playing, C::kUndo, 1, "no matching");
        site.RightHolder = 2;
        ExpectRefusal(*playing, C::kRedo, 1, "no construction rights");
        EXPECT_EQ(site.Redo.Num(), 1);
        site.RightHolder = 1;
        ASSERT_NO_FATAL_FAILURE(Apply(*playing, C::kRedo, C::ObjectCommand{ 1 }));
        ASSERT_EQ(site.Buildings.Num(), 1);
        EXPECT_EQ(site.Buildings[0].Paid, 251);
        EXPECT_EQ(Cash(*playing), 9623);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*playing)), "");
    }

    TEST_F(KestrelConstruction, SaveRestoresOpenTestAndRedoStateAndContinuesWithTheSameDigest)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ 1, C::Weather });
        Apply(*m_Scene, C::kPlace, Request(60));
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 2 });
        Apply(*m_Scene, C::kPlace, Request(90));
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 3 });
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        ASSERT_TRUE(C::QueryAvailability(*restored, 1));
        ASSERT_TRUE(C::QueryAvailability(*restored, 2));
        EXPECT_TRUE(C::QueryAvailability(*restored, 1)->EverOpened);
        EXPECT_EQ(C::QueryAvailability(*restored, 1)->Closures, C::Weather);
        EXPECT_EQ(C::QueryAvailability(*restored, 2)->Status, C::Lifecycle::Yellow);
        EXPECT_FALSE(C::QueryAvailability(*restored, 3));
        EXPECT_EQ(C::Find(*restored)->Redo.Last(), 3u);
        for (auto scene : { m_Scene, restored })
        {
            Apply(*scene, C::kRedo, C::ObjectCommand{ 3 });
            AdvanceTo(*scene, 120);
            Apply(*scene, C::kOpen, C::ObjectCommand{ 2 });
            EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*scene)), "");
        }
        EXPECT_NE(StateDigest::Compute(*restored), before);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelConstruction, CheckpointRejectsARedoStackThatCannotReplayItsDependencies)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(30));
        auto dependent = Request(60);
        dependent.Uses.Support = 1;
        Apply(*m_Scene, C::kPlace, dependent);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        ASSERT_EQ(site.Redo.Num(), 2);
        const auto valid = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(valid.empty());

        const auto* info = GameModuleHost::FindActiveComponent("KestrelConstructionComponent");
        ASSERT_NE(info, nullptr);
        std::vector<u8> block;
        FMemoryWriter writer(block);
        writer.ArIsSaveGame = true;
        info->SerializeSaveGame(writer, &site);
        ASSERT_FALSE(writer.IsError());
        ASSERT_GE(block.size(), 2 * sizeof(u64));
        // The two redo IDs are the last fields of this block. Swap them in the
        // saved bytes to exercise validation independently of capture.
        const auto top = block.end() - static_cast<std::ptrdiff_t>(sizeof(u64));
        std::swap_ranges(top - static_cast<std::ptrdiff_t>(sizeof(u64)), top, top);
        KestrelConstructionComponent malformed;
        FMemoryReader reader(block);
        reader.ArIsSaveGame = true;
        info->SerializeSaveGame(reader, &malformed);
        EXPECT_TRUE(reader.IsError());

        std::swap(site.Redo[0], site.Redo[1]);
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty());
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, valid));
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 2));
    }

    TEST_F(KestrelConstruction, AuthoredSiteSeedsTheSameBookFromYamlAndCookedScene)
    {
        Entity terrain = m_Scene->CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
        terrain.AddComponent<TerrainComponent>();
        auto& site = m_Scene->CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
        site.Parcel = kTerrainId;
        site.OpeningCapital = 10'000;
        site.RefundBasisPoints = 5000;
        const auto initial = StateDigest::Compute(*m_Scene);
        const SceneAssetSerializer cooker;
        auto yaml = Scene::Create();
        auto cooked = Scene::Create();
        ASSERT_TRUE(SceneSerializer(yaml).DeserializeFromYAML(SceneSerializer(m_Scene).SerializeToYAML()));
        ASSERT_TRUE(cooker.DeserializeFromString(cooker.SerializeToString(m_Scene), cooked));
        for (auto scene : { yaml, cooked })
        {
            scene->SetRenderingEnabled(false);
            EXPECT_EQ(StateDigest::Compute(*scene), initial);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            Apply(*scene, C::kPlace, Request());
            Apply(*scene, C::kUndo, C::ObjectCommand{ 1 });
            EXPECT_EQ(Cash(*scene), 9875);
            EXPECT_EQ(Ledger::Find(*scene)->PostingCount, 3u);
        }
        EXPECT_EQ(StateDigest::Compute(*yaml), StateDigest::Compute(*cooked));
    }

    TEST_F(KestrelConstruction, PrototypeCheckpointKeepsOldStructuresAndStartsNativeConstruction)
    {
        auto camera = m_Scene->CreateEntityWithUUID(UUID(C::kStartCamera), "Strategy Camera");
        camera.AddComponent<CameraComponent>().Primary = true;
        m_Scene->CreateEntityWithUUID(UUID(C::kStartTerrain), "Prototype Massif").AddComponent<TerrainComponent>();
        constexpr u64 priorBuilding = 18501003;
        auto legacy = m_Scene->CreateEntityWithUUID(UUID(priorBuilding), "Hut");
        auto& transform = legacy.GetComponent<TransformComponent>();
        transform.Translation = { 30.0f, 2.0f, 30.0f };
        transform.Scale = { 7.0f, 4.0f, 7.0f };
        legacy.AddComponent<MeshComponent>().m_Primitive = MeshPrimitive::Cube;

        const auto oldSave = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, oldSave));
        ASSERT_EQ(C::Find(*restored), nullptr);
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        const auto* site = C::Find(*restored);
        ASSERT_NE(site, nullptr);
        ASSERT_EQ(site->Existing.Num(), 1);
        EXPECT_EQ(site->Existing[0].EntityId, priorBuilding);
        EXPECT_TRUE(restored->TryGetEntityWithUUID(UUID(priorBuilding)));
        EXPECT_EQ(Cash(*restored), 10'000);
        ExpectRefusal(*restored, C::kUndo, priorBuilding, "no matching");
        const auto overlap = Submit(*restored, C::kPlace, Request());
        EXPECT_FALSE(overlap.Accepted);
        EXPECT_NE(overlap.Reason.find("existing structure"), std::string::npos) << overlap.Reason;
        Apply(*restored, C::kPlace, Request(60));
        EXPECT_EQ(Cash(*restored), 9750);

        const auto migratedSave = SaveGameSerializer::CaptureSceneState(*restored);
        const auto migratedDigest = StateDigest::Compute(*restored);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, migratedSave));
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*restored), migratedDigest);
        EXPECT_EQ(Ledger::Find(*restored)->PostingCount, 2u);
    }

    TEST_F(KestrelConstruction, SpeedOneFiveAndAdvanceToAgreeAtTheSameSimulatedInstant)
    {
        std::string reference;
        for (const u32 speed : { 1u, 5u, 0u })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            SetupConstructionSite(*scene);
            auto camera = scene->CreateEntity("Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            camera.GetComponent<TransformComponent>().Translation.x = static_cast<f32>(speed) * 100.0f;
            Apply(*scene, C::kPlace, Request());
            Apply(*scene, C::kTest, C::ObjectCommand{ 1 });
            if (speed == 0)
                AdvanceTo(*scene, 60);
            else
            {
                Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                scene->OnUpdateRuntime(Timestep{ speed == 1 ? 1.0f : 0.25f });
            }
            ASSERT_EQ(Clock::Now(*scene), 60u);
            Apply(*scene, C::kOpen, C::ObjectCommand{ 1 });
            const std::string digest = StateDigest::Compute(*scene).ToString();
            if (reference.empty())
                reference = digest;
            EXPECT_EQ(digest, reference) << "Mode " << speed;
        }
        std::cout << "[KestrelConstruction] Three pacing modes at second 60: " << reference << '\n';
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    using KestrelConstructionScript = KestrelScriptTest;
    TEST_F(KestrelConstructionScript, ManagedConstructionSubmitsAndReadsTheNativeTransaction)
    {
        SetupConstructionSite(*m_Scene);
        ScriptClass checks("Kestrel", "BuildModeChecks");
        const auto run = [&](const char* name)
        {
            MonoMethod* method = checks.GetMethod(name, 0);
            ASSERT_NE(method, nullptr);
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
            EXPECT_FALSE(threw) << name;
        };
        run("Run");
        run("SubmitHut");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(Cash(*m_Scene), 10'000);
        RunFrames(1, 0.0f);
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(Cash(*m_Scene), 9750);
        run("CheckHut");
    }
#endif
} // namespace Kestrel::Tests
