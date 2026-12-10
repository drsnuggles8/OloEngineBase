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
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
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
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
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

    TEST_F(KestrelConstruction, OpeningCapitalPrecedesTheFirstMonthEndRegardlessOfFrameSize)
    {
        std::string reference;
        for (const int steps : { 1, 2 })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            CreateConstructionSite(*scene);
            auto& clock = *Clock::Find(*scene);
            clock.StartDay = 31;
            clock.Pacing.Speed = 5;
            for (int step = 0; step < steps; ++step)
                scene->OnUpdateRuntime(Timestep{ 360.0f / static_cast<f32>(steps) });

            ASSERT_EQ(Clock::Now(*scene), kSecondsPerDay);
            const auto* ledger = Ledger::Find(*scene);
            ASSERT_NE(ledger, nullptr);
            EXPECT_EQ(Ledger::FindBook(*ledger, C::kBook)->ClosedThrough, kFirstMonth.ToIndex());
            EXPECT_EQ(Ledger::MonthSummary(*ledger, C::kBook, kFirstMonth).OwnerContributions, 1'000'000);
            EXPECT_EQ(Ledger::MonthSummary(*ledger, C::kBook, { 1950, 2 }).PostingCount, 0u);
            const auto digest = StateDigest::Compute(*scene).ToString();
            if (steps == 1)
                reference = digest;
            EXPECT_EQ(digest, reference);
        }
    }

    TEST_F(KestrelConstruction, LifecycleAndClosuresKeepFirstOpeningAndTestExpense)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_EQ(Cash(*m_Scene), 1'000'000);
        Apply(*m_Scene, C::kPlace, Request());
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Red);
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(Cash(*m_Scene), 975'000);
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 974'000);
        const auto test = C::QueryAvailability(*m_Scene, 1);
        ASSERT_TRUE(test);
        EXPECT_EQ(test->Status, C::Lifecycle::Yellow);
        EXPECT_FALSE(test->AcceptsOrdinaryGuests());
        EXPECT_FALSE(test->AllowsPassengerRevenue());
        EXPECT_EQ(Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, kFirstMonth).OperatingExpenses, 1'000);
        ExpectRefusal(*m_Scene, C::kOpen, 1, "Complete the test run");
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 999'000) << "test expense stays posted after a full construction refund";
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
        site.RecoveryBasisPoints = 5000;
        const u64 oldAsset = site.Buildings[0].Asset;
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        Apply(*m_Scene, C::kModify, replacement);
        EXPECT_EQ(Cash(*m_Scene), 939'500) << "replacement recovers half the original 25,000";
        EXPECT_EQ(site.Buildings[0].Paid, 45'000);
        EXPECT_EQ(Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook), Ledger::Account::FixedAssets), 45'000);
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Red);
        EXPECT_NE(site.Buildings[0].Asset, oldAsset);
        EXPECT_EQ(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, oldAsset), nullptr);
        EXPECT_EQ(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, site.Buildings[0].Asset)->FirstDepreciationMonth, Ledger::kNoMonth);
        terrain->GetComponent<TransformComponent>().Translation.y = 8.0f;
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 959'500) << "22,500 recovery and a 2,500 demolition expense";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ExpectRefusal(*m_Scene, C::kDemolish, 1, "unavailable");
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, AQueuedConstructionPaymentWaitsForTheOutgoingMonthToClose)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        auto& clock = *Clock::Find(*m_Scene);
        const u64 lastBoundaryInJanuary = 30 * kSecondsPerDay + Clock::ConfigOf(clock).LiftsCloseSecond;
        AdvanceTo(*m_Scene, lastBoundaryInJanuary, 0);
        ASSERT_EQ(clock.State.CalendarCursor, lastBoundaryInJanuary);
        const auto queued = Submit(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        ASSERT_TRUE(queued.Accepted);

        clock.State.Now = 31 * kSecondsPerDay;
        const auto refused = Submit(*m_Scene, C::kPlace, Request(60));
        EXPECT_FALSE(refused.Accepted);
        EXPECT_NE(refused.Reason.find("closes the previous month"), std::string::npos) << refused.Reason;
        RunFrames(1, 0.0f);

        const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(queued.Id);
        EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
        EXPECT_NE(outcome.Reason.find("closes the previous month"), std::string::npos) << outcome.Reason;
        EXPECT_EQ(Cash(*m_Scene), 975'000);
        ASSERT_NE(Ledger::Find(*m_Scene), nullptr);
        EXPECT_EQ(Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook)->ClosedThrough, kFirstMonth.ToIndex());

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
    }

    TEST_F(KestrelConstruction, UndoOfAnUnopenedBuildingReversesOnlyTheOriginalCapexAcrossClosedMonths)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        const auto january = Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, kFirstMonth);
        constexpr Ledger::LedgerMonth february{ 1950, 2 };
        constexpr Ledger::LedgerMonth march{ 1950, 3 };
        AdvanceTo(*m_Scene, 59 * kSecondsPerDay, 0);
        auto& ledger = *Ledger::Find(*m_Scene);
        ASSERT_EQ(Ledger::FindBook(ledger, C::kBook)->ClosedThrough, february.ToIndex());
        EXPECT_EQ(Ledger::MonthSummary(ledger, C::kBook, february).PostingCount, 0u);

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 999'000) << "the paid test expense remains";
        const auto closedJanuary = Ledger::MonthSummary(ledger, C::kBook, kFirstMonth);
        EXPECT_EQ(closedJanuary.Debits, january.Debits);
        EXPECT_EQ(closedJanuary.Credits, january.Credits);
        const auto reversal = Ledger::MonthSummary(ledger, C::kBook, march);
        EXPECT_EQ(reversal.PostingCount, 1u);
        EXPECT_EQ(reversal.Debits[static_cast<sizet>(Ledger::Account::Cash)], 25'000);
        EXPECT_EQ(reversal.Credits[static_cast<sizet>(Ledger::Account::FixedAssets)], 25'000);
        EXPECT_EQ(reversal.Depreciation, 0);
        EXPECT_EQ(reversal.OtherIncome, 0);
        EXPECT_EQ(reversal.LossOnDisposal, 0);
        EXPECT_EQ(reversal.NetProfit, 0);
        EXPECT_TRUE(ledger.Assets.IsEmpty());
        EXPECT_EQ(Ledger::CheckInvariants(ledger), "");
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
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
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
            EXPECT_EQ(Cash(*m_Scene), 975'000);
        }
        Apply(*m_Scene, C::kPlace, candidate);
        EXPECT_EQ(Cash(*m_Scene), 950'000);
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
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);

        terrain.m_HeightmapPath.clear();
        const auto changed = Submit(*m_Scene, C::kPlace, restaurant);
        EXPECT_FALSE(changed.Accepted);
        EXPECT_NE(changed.Reason.find("differs from the terrain pinned"), std::string::npos) << changed.Reason;
        auto flat = Scene::Create();
        flat->SetRenderingEnabled(false);
        SetupConstructionSite(*flat);
        Apply(*flat, C::kPlace, restaurant);
        EXPECT_EQ(Cash(*flat), 840'000);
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
        EXPECT_EQ(Cash(*m_Scene), 974'000);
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
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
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
        EXPECT_EQ(Cash(*m_Scene), 946'500);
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
        EXPECT_EQ(Cash(*m_Scene), 999'999);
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
        EXPECT_EQ(Cash(*m_Scene), 975'000);

        site.RefundBasisPoints = 10'001;
        ExpectRefusal(*m_Scene, C::kUndo, 1, "outside their supported range");
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty()) << "An invalid rate must fail before staging a checkpoint";
        site.RefundBasisPoints = 0;
        EXPECT_FALSE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty());
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 975'000);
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
        ASSERT_EQ(Ledger::RecordExpense(ledger, C::kBook, february, Ledger::ExpenseCategory::OtherExpense, moneyMax - Ledger::ToMinorUnits(site.TestCost)),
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
            std::ofstream(temp / "Assets" / "Hut.olocontent") << "Definitions:\n  - Type: Building\n    Id: kestrel.building.hut\n    SchemaVersion: 2\n"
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
        EXPECT_EQ(Cash(*playing), 974'900);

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
        EXPECT_EQ(Cash(*newWorld), 850'000);

        Apply(*playing, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*playing), 987'450) << "the half-rate refund keeps the fractional whole unit";
        ExpectRefusal(*playing, C::kUndo, 1, "no matching");
        site.RightHolder = 2;
        ExpectRefusal(*playing, C::kRedo, 1, "no construction rights");
        EXPECT_EQ(site.Redo.Num(), 1);
        site.RightHolder = 1;
        ASSERT_NO_FATAL_FAILURE(Apply(*playing, C::kRedo, C::ObjectCommand{ 1 }));
        ASSERT_EQ(site.Buildings.Num(), 1);
        EXPECT_EQ(site.Buildings[0].Paid, 25'100);
        EXPECT_EQ(Cash(*playing), 962'350);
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

    // #1989: the build date is native state. It is the simulated second of the
    // last build (placement, redo or paid replacement), published, saved and digested.
    TEST_F(KestrelConstruction, BuiltAtIsTheLastBuildInstantPublishedSavedAndDigested)
    {
        SetupConstructionSite(*m_Scene);
        const auto builtAt = [&](u64 id) -> std::optional<u64>
        {
            const auto& views = m_Scene->GetGameState().Views;
            const auto ids = views.GetColumn<u64>(C::kBuildingsView, "Id");
            const auto built = views.GetColumn<u64>(C::kBuildingsView, "BuiltAt");
            for (sizet row = 0; row < std::min(ids.size(), built.size()); ++row)
            {
                if (ids[row] == id)
                    return built[row];
            }
            return std::nullopt;
        };
        AdvanceTo(*m_Scene, 600);
        Apply(*m_Scene, C::kPlace, Request());
        EXPECT_EQ(C::Find(*m_Scene)->Buildings[0].BuiltAt, 600u);
        EXPECT_EQ(builtAt(1), 600u) << "published in Kestrel.Buildings";
        const auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<u32>(C::kBuildingsView, "Lifecycle").size(), 1u);
        EXPECT_EQ(views.GetColumn<u32>(C::kBuildingsView, "Lifecycle")[0], static_cast<u32>(C::Lifecycle::Red));
        EXPECT_EQ(views.GetColumn<u32>(C::kBuildingsView, "Closures")[0], 0u);
        const auto resort = views.GetColumn<u64>(C::kSiteView, Ledger::kColumnResort);
        const auto owner = views.GetColumn<u64>(C::kSiteView, Ledger::kColumnOwner);
        ASSERT_EQ(resort.size(), 1u);
        ASSERT_EQ(owner.size(), 1u);
        EXPECT_EQ(resort[0], C::kBook.Resort) << "the site publishes the book it pays from";
        EXPECT_EQ(owner[0], C::kBook.Owner);

        AdvanceTo(*m_Scene, 900);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(C::Find(*m_Scene)->Buildings[0].BuiltAt, 0u) << "an undone building is not built";
        EXPECT_FALSE(builtAt(1));
        AdvanceTo(*m_Scene, 1200);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
        EXPECT_EQ(builtAt(1), 1200u) << "redo builds it again, now";

        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 1260);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 1800);
        auto replacement = Request();
        replacement.Object = 1;
        Apply(*m_Scene, C::kModify, replacement);
        EXPECT_EQ(builtAt(1), 1800u) << "a paid replacement is a new build";

        // Saved: the restored world has the same build date and digest.
        const auto digest = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        ASSERT_NE(C::Find(*restored), nullptr);
        EXPECT_EQ(C::Find(*restored)->Buildings[0].BuiltAt, 1800u);
        EXPECT_EQ(StateDigest::Compute(*restored), digest);

        // Digested: the negative control. One second of BuiltAt moves the digest.
        auto& building = const_cast<C::Building&>(C::Find(*m_Scene)->Buildings[0]);
        ++building.BuiltAt;
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest) << "BuiltAt is covered by the state digest";
        --building.BuiltAt;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);

        // An undone building that claims a build date is a malformed save.
        Apply(*restored, C::kDemolish, C::ObjectCommand{ 1 });
        Apply(*restored, C::kPlace, Request(60));
        Apply(*restored, C::kUndo, C::ObjectCommand{ 2 });
        auto* site = const_cast<KestrelConstructionComponent*>(C::Find(*restored));
        site->Buildings.Last().BuiltAt = 5;
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*restored).empty()) << "capture refuses an undone building with a build date";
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
        for (const u32 previousVersion : { 1u, 2u })
        {
            auto oldVersion = block;
            std::memcpy(oldVersion.data(), &previousVersion, sizeof(previousVersion));
            FMemoryReader oldReader(oldVersion);
            oldReader.ArIsSaveGame = true;
            KestrelConstructionComponent incompatible;
            info->SerializeSaveGame(oldReader, &incompatible);
            EXPECT_TRUE(oldReader.IsError()) << "version " << previousVersion << " (before whole-unit pricing, before BuiltAt) is refused";
        }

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
            EXPECT_EQ(Cash(*scene), 987'500);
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
        EXPECT_EQ(Cash(*restored), 1'000'000);
        ExpectRefusal(*restored, C::kUndo, priorBuilding, "no matching");
        const auto overlap = Submit(*restored, C::kPlace, Request());
        EXPECT_FALSE(overlap.Accepted);
        EXPECT_NE(overlap.Reason.find("existing structure"), std::string::npos) << overlap.Reason;
        Apply(*restored, C::kPlace, Request(60));
        EXPECT_EQ(Cash(*restored), 975'000);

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

    TEST_F(KestrelConstruction, AYearOfMonthClosesAndWeatherMatchesAtEverySpeedAndAfterRestore)
    {
        constexpr u64 day = kSecondsPerDay;
        constexpr u64 year = 365 * day;
        m_Scene->CreateEntityWithUUID(UUID(kSiteId + 1), "Weather").AddComponent<KestrelWeatherComponent>();
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 59 * day, 0); // First opening is in March.
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        const auto start = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(start.empty());

        const auto paced = [](Scene& scene, u64 target, u32 speed)
        {
            Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
            const auto* clock = Clock::Find(scene);
            ASSERT_NE(clock, nullptr);
            const auto secondsPerFrame = static_cast<f32>(day / Clock::RateOf(*clock, speed));
            const u64 frames = (target - Clock::Now(scene)) / day;
            for (u64 frame = 0; frame < frames; ++frame)
                scene.OnUpdateRuntime(Timestep{ secondsPerFrame });
            ASSERT_EQ(Clock::Now(scene), target);
        };
        std::string reference;
        for (const u32 speed : { 0u, 1u, 2u, 3u, 4u, 5u })
        {
            SCOPED_TRACE(speed);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, start));
            if (speed == 0)
                AdvanceTo(*scene, year, 0);
            else
                paced(*scene, year, speed);

            const auto* ledger = Ledger::Find(*scene);
            ASSERT_NE(ledger, nullptr);
            EXPECT_EQ(Ledger::FindBook(*ledger, C::kBook)->ClosedThrough, (Ledger::LedgerMonth{ 1950, 12 }.ToIndex()));
            for (u32 month = 1; month <= 12; ++month)
                EXPECT_EQ(Ledger::MonthSummary(*ledger, C::kBook, { 1950, month }).PostingCount, month == 1 || month >= 3 ? (month == 1 ? 3u : 1u) : 0u);
            EXPECT_EQ(Ledger::YearSummary(*ledger, C::kBook, 1949).Depreciation, 208);
            EXPECT_EQ(Ledger::YearSummary(*ledger, C::kBook, 1950).Depreciation, 833);
            EXPECT_EQ(Cash(*scene), 974'000);
            ASSERT_NE(Weather::Find(*scene), nullptr);
            EXPECT_EQ(Weather::Find(*scene)->DayStart, year);
            const std::string digest = StateDigest::Compute(*scene).ToString();
            if (speed == 0)
                reference = digest;
            EXPECT_EQ(digest, reference);
        }

        paced(*m_Scene, 120 * day, 5); // Save with April closed and the new fiscal year open.
        const auto checkpoint = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(checkpoint.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, checkpoint));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        paced(*restored, year, 5);
        EXPECT_EQ(StateDigest::Compute(*restored).ToString(), reference);
        std::cout << "[KestrelConstruction] Twelve month closes at all five speeds, AdvanceTo and save/resume: " << reference << '\n';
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
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
        RunFrames(1, 0.0f);
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(Cash(*m_Scene), 975'000);
        run("CheckHut");
    }
#endif
} // namespace Kestrel::Tests
