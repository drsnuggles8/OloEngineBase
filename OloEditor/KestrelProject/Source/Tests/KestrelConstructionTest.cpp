// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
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
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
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
#include <initializer_list>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;

    using namespace ConstructionFixture;

    using KestrelConstruction = KestrelSceneTest;

    TEST_F(KestrelConstruction, AStalePriceRefusesTheStableDefinition)
    {
        SetupConstructionSite(*m_Scene);
        auto command = Request();
        ++command.QuotedCost;
        const auto before = StateDigest::Compute(*m_Scene);
        const auto stale = Submit(*m_Scene, C::kPlace, command);
        EXPECT_FALSE(stale.Accepted);
        EXPECT_NE(stale.Reason.find("price has just changed"), std::string::npos) << stale.Reason;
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
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Green) << "a building is open once it is built";
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(Cash(*m_Scene), 975'000);
        ExpectRefusal(*m_Scene, C::kTest, 1, "needs no test");
        EXPECT_EQ(Cash(*m_Scene), 975'000);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000) << "a full construction refund just after it was built";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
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
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open");
        ExpectRefusal(*m_Scene, C::kTest, 1, "needs no test");

        auto replacement = Request(30, "kestrel.building.ticket_office");
        replacement.Object = 1;
        site.RecoveryBasisPoints = 5000;
        const u64 oldAsset = site.Records[0].Asset;
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        Apply(*m_Scene, C::kModify, replacement);
        EXPECT_EQ(Cash(*m_Scene), 942'500) << "replacement recovers half the original 25,000";
        EXPECT_EQ(site.Records[0].Paid, 45'000);
        EXPECT_EQ(Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook), Ledger::Account::FixedAssets), 45'000);
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Green) << "and so is its replacement";
        EXPECT_NE(site.Records[0].Asset, oldAsset);
        EXPECT_EQ(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, oldAsset), nullptr);
        EXPECT_NE(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, site.Records[0].Asset)->FirstDepreciationMonth, Ledger::kNoMonth);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open");
        terrain->GetComponent<TransformComponent>().Translation.y = 8.0f;
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 962'500) << "22,500 recovery and a 2,500 demolition expense";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ExpectRefusal(*m_Scene, C::kDemolish, 1, "is gone");
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, AQueuedConstructionPaymentWaitsForTheOutgoingMonthToClose)
    {
        SetupConstructionSite(*m_Scene);
        // A piste: a building could no longer be undone at the end of the month.
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Trail, "kestrel.work.trail", { { 30, 30 }, { 30, 80 } }, 2.0f));
        const i64 afterPlacement = Cash(*m_Scene);
        auto& clock = *Clock::Find(*m_Scene);
        const u64 lastBoundaryInJanuary = 30 * kSecondsPerDay + Clock::ConfigOf(clock).LiftsCloseSecond;
        AdvanceTo(*m_Scene, lastBoundaryInJanuary, 0);
        ASSERT_EQ(clock.State.CalendarCursor, lastBoundaryInJanuary);
        const auto queued = Submit(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        ASSERT_TRUE(queued.Accepted);

        clock.State.Now = 31 * kSecondsPerDay;
        const auto refused = Submit(*m_Scene, C::kPlace, Request(60));
        EXPECT_FALSE(refused.Accepted);
        EXPECT_NE(refused.Reason.find("books for last month"), std::string::npos) << refused.Reason;
        RunFrames(1, 0.0f);

        const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(queued.Id);
        EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
        EXPECT_NE(outcome.Reason.find("books for last month"), std::string::npos) << outcome.Reason;
        EXPECT_EQ(Cash(*m_Scene), afterPlacement);
        ASSERT_NE(Ledger::Find(*m_Scene), nullptr);
        EXPECT_EQ(Ledger::FindBook(*Ledger::Find(*m_Scene), C::kBook)->ClosedThrough, kFirstMonth.ToIndex());

        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
    }

    TEST_F(KestrelConstruction, UndoOfAnUnopenedBuildingReversesOnlyTheOriginalCapexAcrossClosedMonths)
    {
        SetupConstructionSite(*m_Scene).TestDurationSeconds = static_cast<u32>(90 * kSecondsPerDay); // after its test it would open
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { 60, 40 }, { 60, 120 } }, kLiftCorridor));
        const Ledger::Money paid = C::Find(*m_Scene)->Records[0].Paid;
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
        EXPECT_EQ(reversal.Debits[static_cast<sizet>(Ledger::Account::Cash)], paid);
        EXPECT_EQ(reversal.Credits[static_cast<sizet>(Ledger::Account::FixedAssets)], paid);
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
        // A lift-kind record (#1990): the lift segment follows its lifecycle.
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { 60, 40 }, { 60, 120 } }, kLiftCorridor));

        constexpr u64 object = 1;
        Apply(*m_Scene, kEditNode, Node{ 1, { 0, 0 }, NodeKind::LiftStation });
        Apply(*m_Scene, kEditNode, Node{ 2, { 0, 1000 }, NodeKind::LiftStation, object });
        const auto missing = Submit(*m_Scene, kEditNode, Node{ 3, { 0, 2000 }, NodeKind::LiftStation, 42 });
        EXPECT_FALSE(missing.Accepted);
        EXPECT_NE(missing.Reason.find("not on the site"), std::string::npos) << missing.Reason;
        Apply(*m_Scene, kEditNode, Node{ 3, { 0, 2000 }, NodeKind::LiftStation });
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
        EXPECT_EQ(snapshot(ElementKind::Node, 3).State, Availability::Open) << "unbound";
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
        EXPECT_NE(outside.Reason.find("over the edge"), std::string::npos) << outside.Reason;
        Apply(*m_Scene, C::kPlace, Request(108.0f));
        ASSERT_EQ(site.Records.Num(), 1);
        EXPECT_FLOAT_EQ(site.Records[0].Center.y, 7.0f);
    }

    TEST_F(KestrelConstruction, UndoChecksDependentsLandRightsAndRecordedEffects)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        auto dependent = Request(60);
        dependent.Uses = { 1, 0, 0 };
        Apply(*m_Scene, C::kPlace, dependent);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "stands on this");
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        // A grading (3) and a forest clearing (4) the next huts stand on.
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 120, 30, 8, 1.0f));
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 180, 30, 8));
        for (const auto& [source, uses, reason] : { std::tuple{ u64{ 3 }, C::SiteUse{ 0, 3, 0 }, "levelled ground" },
                                                    std::tuple{ u64{ 4 }, C::SiteUse{ 0, 0, 4 }, "this clearing" } })
        {
            auto onEffect = Request(source == 3 ? 120.0f : 180.0f);
            onEffect.Uses = uses;
            Apply(*m_Scene, C::kPlace, onEffect);
            ExpectRefusal(*m_Scene, C::kUndo, source, reason);
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        }
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 4 });
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 3 });
        site.RightHolder = 2;
        ExpectRefusal(*m_Scene, C::kUndo, 1, "changed hands");
        site.RightHolder = 1;
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        const auto beforeTerrainMove = StateDigest::Compute(*m_Scene);
        terrain->GetComponent<TransformComponent>().Translation.y = 5.0f;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), beforeTerrainMove);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "not the one this game began on");
        terrain->GetComponent<TransformComponent>().Translation.y = 0.0f;
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
    }

    TEST_F(KestrelConstruction, EveryPlacementStageCanFailWithoutPublishingChanges)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        // A grading (2), and a clearing (3) on it, that the candidate stands on.
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 60, 30, 8, 1.0f));
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 60, 30, 8, 0.0f, { 0, 2, 0 }));
        auto candidate = Request(60);
        candidate.Uses = { 1, 2, 3 };
        const auto before = StateDigest::Compute(*m_Scene);
        const auto postings = Ledger::Find(*m_Scene)->PostingCount;
        const auto cash = Cash(*m_Scene);
        for (const auto stage : { C::FailureAt::Dependencies, C::FailureAt::Rights, C::FailureAt::Land, C::FailureAt::Terrain,
                                  C::FailureAt::Forest, C::FailureAt::Money })
        {
            SCOPED_TRACE(static_cast<int>(stage));
            const auto verdict = C::Place(*m_Scene, candidate, stage);
            EXPECT_FALSE(verdict.Accepted);
            EXPECT_NE(verdict.Reason.find("injected"), std::string::npos) << verdict.Reason;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
            EXPECT_EQ(Ledger::Find(*m_Scene)->PostingCount, postings);
            EXPECT_EQ(Cash(*m_Scene), cash);
        }
        Apply(*m_Scene, C::kPlace, candidate);
        EXPECT_EQ(Cash(*m_Scene), cash - 25'000);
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
        EXPECT_NE(changed.Reason.find("not the one this game began on"), std::string::npos) << changed.Reason;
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
        // Closed and opened once: then it stays, however new it is. Opening what is open would change nothing.
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 2 });
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 2 });
        ExpectRefusal(*m_Scene, C::kUndo, 2, "has been open");

        // Ctrl+Z names the selected building when a placement tool is inactive.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 2));
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 2)->EverOpened);
        EXPECT_EQ(Cash(*m_Scene), 975'000);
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
        EXPECT_NE(refusal.Reason.find("not the one this game began on"), std::string::npos) << refusal.Reason;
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
        EXPECT_NE(refusal.Reason.find("baked to a height map"), std::string::npos) << refusal.Reason;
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
        EXPECT_NE(refusal.Reason.find("not the one this game began on"), std::string::npos) << refusal.Reason;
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
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        auto dependent = Request(60);
        dependent.Uses.Support = 1;
        Apply(*m_Scene, C::kPlace, dependent);
        dependent = Request(90);
        dependent.Uses.Support = 2;
        Apply(*m_Scene, C::kPlace, dependent);
        Apply(*m_Scene, C::kPlace, Request(120));
        for (u64 id : { 4u, 3u, 2u })
            Apply(*m_Scene, C::kUndo, C::ObjectCommand{ id });
        ASSERT_EQ(site.Redo.Num(), 3);

        AdvanceTo(*m_Scene, 1200); // in service: demolishing no longer gives its price back
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        ASSERT_EQ(site.Redo.Num(), 1);
        EXPECT_EQ(site.Redo.Last(), 4u);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 4));
        EXPECT_EQ(site.Records.Num(), 1);
        EXPECT_EQ(Cash(*m_Scene), 947'500);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, AFailedLedgerPostingIsARefusedCommandAndLeavesTheWorldUnchanged)
    {
        SetupConstructionSite(*m_Scene);
        auto& ledger = *Ledger::Find(*m_Scene);
        ledger.NextAssetId = std::numeric_limits<u64>::max();
        const auto before = StateDigest::Compute(*m_Scene);
        const auto receipt = Submit(*m_Scene, C::kPlace, Request());
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        RunFrames(1, 0.0f);
        const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(receipt.Id);
        EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
        EXPECT_NE(outcome.Reason.find("no free asset ID"), std::string::npos) << outcome.Reason;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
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
        EXPECT_NE(blocked.Reason.find("already stands here"), std::string::npos) << blocked.Reason;
        EXPECT_EQ(Cash(*m_Scene), 975'000);

        site.RefundBasisPoints = 10'001;
        ExpectRefusal(*m_Scene, C::kUndo, 1, "out of range");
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
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 1200); // in service: replacing and demolishing post twice
        const u64 originalAsset = site.Records[0].Asset;
        auto& ledger = *Ledger::Find(*m_Scene);
        const auto requireRollback = [&](std::string_view command, const auto& request, std::string_view reason)
        {
            const auto before = StateDigest::Compute(*m_Scene);
            const auto receipt = Submit(*m_Scene, command, request);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            RunFrames(1, 0.0f);
            const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(receipt.Id);
            EXPECT_EQ(outcome.Status, GameCommandStatus::Refused);
            EXPECT_EQ(outcome.Reason, reason);
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
            EXPECT_NE(Ledger::FindAsset(ledger, C::kBook, originalAsset), nullptr);
            EXPECT_EQ(Ledger::CheckInvariants(ledger), "");
        };

        const u64 nextAsset = ledger.NextAssetId;
        ledger.NextAssetId = std::numeric_limits<u64>::max();
        auto replacement = Request(30, "kestrel.building.ticket_office");
        replacement.Object = 1;
        requireRollback(C::kModify, replacement, "Fault: the ledger has no free asset ID.");
        ledger.NextAssetId = nextAsset;

        constexpr Ledger::LedgerMonth february{ 1950, 2 };
        constexpr auto moneyMax = std::numeric_limits<Ledger::Money>::max();
        ASSERT_EQ(Ledger::RecordExpense(ledger, C::kBook, february, Ledger::ExpenseCategory::OtherExpense, moneyMax - Ledger::ToMinorUnits(site.TestCost)),
                  Ledger::PostingError::None);
        ASSERT_EQ(Ledger::DrawLoan(ledger, C::kBook, february, moneyMax - 1000), Ledger::PostingError::None);
        requireRollback(C::kDemolish, C::ObjectCommand{ 1 }, Ledger::Describe(Ledger::PostingError::Overflow));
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
        // The rules for level ground, which every placement reads (#2157).
        std::filesystem::copy_file(ProjectDirectory() / "Assets/Content/Works.olocontent", temp / "Assets" / "Works.olocontent");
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
        stale.Points[0].x = 60.0f;
        const auto* validator = GameModuleHost::GetActive()->FindCommand(C::kPlace);
        ASSERT_NE(validator, nullptr);
        EXPECT_TRUE(validator->Validate(*playing, &stale).Accepted);
        auto newWorld = Scene::Create();
        newWorld->SetRenderingEnabled(false);
        SetupConstructionSite(*newWorld);
        const auto refusal = Submit(*newWorld, C::kPlace, stale);
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("price has just changed"), std::string::npos) << refusal.Reason;
        ASSERT_NO_FATAL_FAILURE(Apply(*newWorld, C::kPlace, Request(60.0f)));
        EXPECT_EQ(Cash(*newWorld), 850'000);

        Apply(*playing, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*playing), 987'450) << "the half-rate refund keeps the fractional whole unit";
        ExpectRefusal(*playing, C::kUndo, 1, "nothing to undo");
        site.RightHolder = 2;
        ExpectRefusal(*playing, C::kRedo, 1, "does not belong to the resort");
        EXPECT_EQ(site.Redo.Num(), 1);
        site.RightHolder = 1;
        ASSERT_NO_FATAL_FAILURE(Apply(*playing, C::kRedo, C::ObjectCommand{ 1 }));
        ASSERT_EQ(site.Records.Num(), 1);
        EXPECT_EQ(site.Records[0].Paid, 25'100);
        EXPECT_EQ(Cash(*playing), 962'350);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*playing)), "");
    }

    TEST_F(KestrelConstruction, SaveRestoresOpenTestAndRedoStateAndContinuesWithTheSameDigest)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request());
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ 1, C::Weather });
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { 60, 40 }, { 60, 120 } }, kLiftCorridor));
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
            const auto ids = views.GetColumn<u64>(C::kRecordsView, "Id");
            const auto built = views.GetColumn<u64>(C::kRecordsView, "BuiltAt");
            for (sizet row = 0; row < std::min(ids.size(), built.size()); ++row)
            {
                if (ids[row] == id)
                    return built[row];
            }
            return std::nullopt;
        };
        AdvanceTo(*m_Scene, 600);
        Apply(*m_Scene, C::kPlace, Request());
        EXPECT_EQ(C::Find(*m_Scene)->Records[0].BuiltAt, 600u);
        EXPECT_EQ(builtAt(1), 600u) << "published in Kestrel.ConstructionRecords";
        const auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(views.GetColumn<u32>(C::kRecordsView, "Lifecycle").size(), 1u);
        EXPECT_EQ(views.GetColumn<u32>(C::kRecordsView, "Lifecycle")[0], static_cast<u32>(C::Lifecycle::Green));
        EXPECT_EQ(views.GetColumn<u32>(C::kRecordsView, "Closures")[0], 0u);
        const auto resort = views.GetColumn<u64>(C::kSiteView, Ledger::kColumnResort);
        const auto owner = views.GetColumn<u64>(C::kSiteView, Ledger::kColumnOwner);
        ASSERT_EQ(resort.size(), 1u);
        ASSERT_EQ(owner.size(), 1u);
        EXPECT_EQ(resort[0], C::kBook.Resort) << "the site publishes the book it pays from";
        EXPECT_EQ(owner[0], C::kBook.Owner);

        AdvanceTo(*m_Scene, 900);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(C::Find(*m_Scene)->Records[0].BuiltAt, 0u) << "an undone building is not built";
        EXPECT_FALSE(builtAt(1));
        AdvanceTo(*m_Scene, 1200);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
        EXPECT_EQ(builtAt(1), 1200u) << "redo builds it again, now";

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
        EXPECT_EQ(C::Find(*restored)->Records[0].BuiltAt, 1800u);
        EXPECT_EQ(StateDigest::Compute(*restored), digest);

        // Digested: the negative control. One second of BuiltAt moves the digest.
        auto& building = const_cast<C::Record&>(C::Find(*m_Scene)->Records[0]);
        ++building.BuiltAt;
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest) << "BuiltAt is covered by the state digest";
        --building.BuiltAt;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);

        // An undone building that claims a build date is a malformed save.
        Apply(*restored, C::kDemolish, C::ObjectCommand{ 1 });
        Apply(*restored, C::kPlace, Request(60));
        Apply(*restored, C::kUndo, C::ObjectCommand{ 2 });
        auto* site = const_cast<KestrelConstructionComponent*>(C::Find(*restored));
        site->Records.Last().BuiltAt = 5;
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
        for (const u32 previousVersion : { 1u, 2u, 3u, 4u })
        {
            auto oldVersion = block;
            std::memcpy(oldVersion.data(), &previousVersion, sizeof(previousVersion));
            FMemoryReader oldReader(oldVersion);
            oldReader.ArIsSaveGame = true;
            KestrelConstructionComponent incompatible;
            info->SerializeSaveGame(oldReader, &incompatible);
            EXPECT_TRUE(oldReader.IsError()) << "version " << previousVersion << " (before generic records, #1990) is refused";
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

    TEST_F(KestrelConstruction, SaveWithYellowBuildingIsRefusedCleanly)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(30));
        ASSERT_EQ(site.Records.Num(), 1);
        ASSERT_EQ(site.Undo.Num(), 1);
        ASSERT_EQ(site.Redo.Num(), 0);

        const auto* info = GameModuleHost::FindActiveComponent("KestrelConstructionComponent");
        ASSERT_NE(info, nullptr);
        std::vector<u8> block;
        FMemoryWriter writer(block);
        writer.ArIsSaveGame = true;
        info->SerializeSaveGame(writer, &site);
        ASSERT_FALSE(writer.IsError());
        constexpr sizet kTailAfterTestReadyAt = 4 + 1 + 1 + 1 + (4 + 8) + 4;
        constexpr sizet kTailAfterStatus = 1 + 1 + (4 + 8) + 4;
        ASSERT_GE(block.size(), kTailAfterTestReadyAt + sizeof(u64));
        const sizet testReadyOffset = block.size() - kTailAfterTestReadyAt - sizeof(u64);
        const sizet statusOffset = block.size() - kTailAfterStatus - 1;

        // A building saved in Lifecycle::Yellow is rejected cleanly on load without half-loading.
        std::vector<u8> invalidYellow = block;
        const u64 readyAt = 120;
        std::memcpy(invalidYellow.data() + testReadyOffset, &readyAt, sizeof(readyAt));
        invalidYellow[statusOffset] = static_cast<u8>(C::Lifecycle::Yellow);
        KestrelConstructionComponent rejected;
        FMemoryReader reader(invalidYellow);
        reader.ArIsSaveGame = true;
        info->SerializeSaveGame(reader, &rejected);
        EXPECT_TRUE(reader.IsError());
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
            // The world starts as Play and a new game start it: NewWorld opens the
            // book with the authored site's capital.
            scene->PrepareNewGameWorld({});
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            Apply(*scene, C::kPlace, Request());
            Apply(*scene, C::kUndo, C::ObjectCommand{ 1 });
            EXPECT_EQ(Cash(*scene), 987'500);
            EXPECT_EQ(Ledger::Find(*scene)->PostingCount, 3u);
        }
        EXPECT_EQ(StateDigest::Compute(*yaml), StateDigest::Compute(*cooked));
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
        AdvanceTo(*m_Scene, 59 * day, 0); // open, and wearing, since January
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
                EXPECT_EQ(Ledger::MonthSummary(*ledger, C::kBook, { 1950, month }).PostingCount, month == 1 ? 3u : 1u);
            EXPECT_EQ(Ledger::YearSummary(*ledger, C::kBook, 1949).Depreciation, 416);
            EXPECT_EQ(Ledger::YearSummary(*ledger, C::kBook, 1950).Depreciation, 834);
            EXPECT_EQ(Cash(*scene), 975'000);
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

        // #1990: the tool sends the grading its footprint stands on as Uses, from
        // the native quote, and the module refuses the placement without it.
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 60, 30, 10, 1.0f));
        const u64 grading = C::Find(*m_Scene)->Records.Last().Id;
        run("SubmitHutOnGrading");
        RunFrames(1, 0.0f);
        const auto& hut = C::Find(*m_Scene)->Records.Last();
        EXPECT_EQ(hut.Kind, C::Kind::Building);
        EXPECT_EQ(hut.Uses.TerrainSource, grading);
        EXPECT_FLOAT_EQ(hut.Center.y, 3.0f) << "a 4 m hut on 1 m of grading";

        const auto cash = Cash(*m_Scene);
        Input::EndScriptTick();
        Input::OnKeyAction(Key::F2, true);
        Input::OnKeyAction(Key::F2, false);
        Input::OnCharTyped('b');
        Input::OnCharTyped('a');
        Input::OnCharTyped('a');
        Input::OnCharTyped(0xE9);
        Input::OnKeyAction(Key::Backspace, true);
        Input::OnKeyAction(Key::Backspace, false);
        Input::OnCharTyped('B');
        Input::OnKeyAction(Key::Enter, true);
        Input::OnKeyAction(Key::Enter, false);
        run("CheckTrailText");
        Input::EndScriptTick();
        Input::Update();
        Input::Update();

        // PR #2034 review: an open name field keeps its text when the pointer
        // leaves the viewport between ticks.
        Input::OnKeyAction(Key::F2, true);
        Input::OnKeyAction(Key::F2, false);
        run("OpenTrailName");
        Input::EndScriptTick();
        Input::Update();
        for (const char c : std::string_view("Ridge"))
            Input::OnCharTyped(static_cast<u32>(c));
        Input::OnKeyAction(Key::Enter, true);
        Input::OnKeyAction(Key::Enter, false);
        run("FinishTrailNameOffViewport");
        Input::EndScriptTick();
        Input::Update();
        Input::Update();
        run("SubmitTrail");
        ASSERT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
        RunFrames(1, 0.0f);
        ASSERT_EQ(C::Find(*m_Scene)->Records.Last().Kind, C::Kind::Trail);
        EXPECT_EQ(Cash(*m_Scene), cash - 30'000);
        run("CheckTrailView");
    }

    TEST_F(KestrelConstructionScript, TrailShortcutsIgnoreKeysHeldThroughNamingAndViewportReentry)
    {
        SetupConstructionSite(*m_Scene);
        struct ResetInputGuard
        {
            ~ResetInputGuard()
            {
                SyntheticInput::Reset();
                Input::EndScriptTick();
                Input::Update();
                Input::Update();
            }
        } resetInput;

        ScriptClass checks("Kestrel", "BuildModeChecks");
        const auto run = [&](const char* name)
        {
            MonoMethod* method = checks.GetMethod(name, 0);
            ASSERT_NE(method, nullptr);
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
            EXPECT_FALSE(threw) << name;
        };

        // Mirror the engine loop: Input::Update() snapshots physical/synthetic keys
        // before the script tick, and Input::EndScriptTick() clears tick latches after.
        const auto runTick = [&](const char* name)
        {
            Input::Update();
            run(name);
            Input::EndScriptTick();
        };

        // 1. Holding R while closing the name field must not change the advertised rating.
        SyntheticInput::Reset();
        Input::EndScriptTick();
        Input::Update();
        Input::Update();

        Input::OnKeyAction(Key::F2, true);
        Input::OnKeyAction(Key::F2, false);
        runTick("BeginTrailHoldRThroughNaming");

        SyntheticInput::SetKey(Key::R, true);
        for (const char c : std::string_view("Ridge"))
            Input::OnCharTyped(static_cast<u32>(c));
        Input::OnKeyAction(Key::Enter, true);
        Input::OnKeyAction(Key::Enter, false);
        runTick("CloseTrailNamingWhileHoldingR");

        // R is still physically held on the first eligible tick after naming closes.
        runTick("VerifyTrailHeldRDidNotCycleRating");

        SyntheticInput::SetKey(Key::R, false);
        runTick("ReleaseTrailHeldR");

        SyntheticInput::SetKey(Key::R, true);
        runTick("VerifyTrailFreshRPressCyclesRating");
        SyntheticInput::SetKey(Key::R, false);
        Input::Update();
        Input::EndScriptTick();

        // 2. Holding Enter outside the viewport and moving back in must not buy a trail.
        SyntheticInput::SetKey(Key::Enter, true);
        runTick("BeginTrailHoldEnterOutsideViewport");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);

        // Pointer re-enters viewport while Enter is still physically held.
        runTick("VerifyTrailHeldEnterAcrossViewportReentryDoesNotBuild");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);

        SyntheticInput::SetKey(Key::Enter, false);
        runTick("ReleaseTrailHeldEnter");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 0u);

        // A fresh tap between ticks (latched only, already released) still submits BuildTrail.
        Input::OnKeyAction(Key::Enter, true);
        Input::OnKeyAction(Key::Enter, false);
        runTick("VerifyTrailFreshEnterTapBuilds");
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
    }
#endif

    TEST(KestrelConstructionSaveCopies, LoadCopiedPlayerSaves)
    {
        const auto env = OloEngine::Env::Get("OLO_TEST_SAVE_COPIES");
        if (!env || env->empty())
            GTEST_SKIP() << "Set OLO_TEST_SAVE_COPIES to test copied player saves";

        const std::filesystem::path dir(*env);
        ASSERT_TRUE(std::filesystem::exists(dir)) << dir.string();
        auto scene = OloEngine::Scene::Create();
        scene->SetRenderingEnabled(false);
        u32 tested = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".olosave")
                continue;
            if (entry.path().parent_path().filename() == "Incompatible")
                continue;
            const auto res = OloEngine::SaveGameManager::LoadFile(*scene, entry.path());
            const auto fail = OloEngine::SaveGameManager::GetLastLoadFailure();
            std::cout << "[SaveCopy] " << std::filesystem::relative(entry.path(), dir).string()
                      << " result=" << OloEngine::ToString(res)
                      << " msg=\"" << fail.Message << "\"\n";
            EXPECT_EQ(res, OloEngine::SaveLoadResult::Success)
                << entry.path().string() << ": " << fail.Message;
            if (res == OloEngine::SaveLoadResult::Success)
                ++tested;
        }
        EXPECT_GT(tested, 0u);
    }
} // namespace Kestrel::Tests
