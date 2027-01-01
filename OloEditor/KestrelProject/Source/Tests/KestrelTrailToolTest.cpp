// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/PisteReport.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace Trails = PisteNetwork;
    using KestrelTrails = KestrelSceneTest;

    namespace
    {
        Trails::TrailCommand DrawRun(const Scene& scene)
        {
            Trails::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            trail.Count = 4;
            trail.Points = { Trails::Point{ 4000, 10000 }, { 9000, 10000 }, { 17000, 10000 }, { 22000, 10000 } };
            trail.WidthsCm = { 600, 800, 1200, 1600 };
            std::ranges::copy(std::string_view("East Ridge"), trail.Name.begin());
            trail.QuotedCost = C::GetTrailPreview(scene, trail).Cost;
            return trail;
        }

        Trails::TrailCommand Branch(const Scene& scene)
        {
            auto trail = DrawRun(scene);
            trail.Count = 3;
            trail.From = 2;
            trail.To = 3;
            trail.Points = { Trails::Point{ 9000, 10000 }, { 13000, 15000 }, { 17000, 10000 } };
            trail.WidthsCm = { 800, 600, 1200 };
            trail.Name = {};
            std::ranges::copy(std::string_view("Shortcut"), trail.Name.begin());
            trail.QuotedCost = C::GetTrailPreview(scene, trail).Cost;
            return trail;
        }

        void Refuses(Scene& scene, const Trails::TrailCommand& trail, std::string_view expected)
        {
            const auto before = StateDigest::Compute(scene);
            const auto preview = C::GetTrailPreview(scene, trail);
            const auto receipt = Submit(scene, Trails::kBuildTrail, trail);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_EQ(receipt.Reason, preview.Verdict.Reason);
            EXPECT_NE(receipt.Reason.find(expected), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }
    } // namespace

    TEST_F(KestrelTrails, RepeatedSixthPointIdentifiesTheCorrectionWithoutPosting)
    {
        SetupConstructionSite(*m_Scene);
        auto run = DrawRun(*m_Scene);
        run.Count = 6;
        run.Points[4] = run.Points[5] = { 23000, 10000 };
        run.WidthsCm[4] = run.WidthsCm[5] = 1000;
        Refuses(*m_Scene, run, "on top of each other");
        // Distinct centimetres can land less than 1 cm apart in the footprint.
        ++run.Points[5].X;
        Refuses(*m_Scene, run, "on top of each other");
    }

    TEST_F(KestrelTrails, AnEditOnlySnapsToOlderJunctions)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const auto main = site.Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Branch(*m_Scene)));
        const auto branch = site.Records.Last().Id;
        glm::vec3 hit{ 132, 0, 150 };
        EXPECT_EQ(Trails::SnapTrailPoint(*m_Scene, hit, main), 0u);
        EXPECT_FLOAT_EQ(hit.x, 132.0f);
        EXPECT_EQ(Trails::SnapTrailPoint(*m_Scene, hit, branch), 0u);
        EXPECT_NE(Trails::SnapTrailPoint(*m_Scene, hit), 0u);
        hit = { 91, 0, 100 };
        EXPECT_EQ(Trails::SnapTrailPoint(*m_Scene, hit, branch), 2u);
    }

    TEST_F(KestrelTrails, EditReplacesOneRouteAtomicallyAndNeverRestoresAnOpeningRefund)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto initial = Cash(*m_Scene);
        auto run = DrawRun(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        run.Edit = site.Records[0].Id;
        const auto piste = site.Records[0].Trail.Piste;
        run.Points[1].Z += 1000;
        const auto quote = C::GetTrailPreview(*m_Scene, run);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        run.QuotedCost = quote.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        EXPECT_EQ(Cash(*m_Scene), initial - quote.Cost);
        ASSERT_EQ(site.Records.Num(), 1);
        EXPECT_EQ(site.Records[0].Trail.Piste, piste);
        EXPECT_FLOAT_EQ(site.Records[0].Shape.Points[1].y, 110.0f);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ run.Edit }));
        Refuses(*m_Scene, run, "Close this piste");
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ run.Edit }));
        run.Count = 3;
        run.QuotedCost = C::GetTrailPreview(*m_Scene, run).Cost;
        const auto before = StateDigest::Compute(*m_Scene);
        ++run.QuotedCost;
        EXPECT_FALSE(Submit(*m_Scene, Trails::kBuildTrail, run).Accepted);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
        --run.QuotedCost;
        const auto cash = Cash(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        EXPECT_EQ(Cash(*m_Scene), cash - run.QuotedCost);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetGraph().Segments.size(), 2u);
        ExpectRefusal(*m_Scene, C::kUndo, run.Edit, "has been open");
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ run.Edit }));
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));
        EXPECT_TRUE(C::Find(*copy)->Records[0].EverOpened);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ run.Edit }));
        EXPECT_TRUE(Trails::Find(*m_Scene)->GetPistes().empty());
    }

    // The facts in the piste's panel (#2288) are the numbers the tool quoted when it was built.
    TEST_F(KestrelTrails, ThePanelsFactsAreTheOnesItWasBuiltWith)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto run = DrawRun(*m_Scene);
        const auto quote = C::GetTrailPreview(*m_Scene, run);
        EXPECT_FALSE(PisteReport::ShapeOf(*m_Scene, 1)) << "nothing is there yet";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        const auto shape = PisteReport::ShapeOf(*m_Scene, site.Records[0].Id);
        ASSERT_TRUE(shape);
        EXPECT_NEAR(shape->Length, quote.Length, 0.5);
        EXPECT_NEAR(shape->Top - shape->Bottom, quote.Drop, 0.1);
        EXPECT_NEAR(shape->Steepest, quote.Gradient, 0.5);
        EXPECT_FLOAT_EQ(shape->Narrowest, 6.0f);
        EXPECT_FLOAT_EQ(shape->Widest, 16.0f);
        EXPECT_EQ(shape->Signed, "Red");
        EXPECT_EQ(shape->Measured, "Blue");
        ASSERT_EQ(shape->Heights.Num(), PisteReport::kProfilePoints);
        EXPECT_FLOAT_EQ(shape->Heights[0], shape->Top);
        EXPECT_NEAR(shape->Heights.Last(), shape->Bottom, 0.01f);
        EXPECT_GE(shape->SteepestAt, 0.0f);
        EXPECT_LE(shape->SteepestAt, 1.0f);
    }

    TEST_F(KestrelTrails, OnlyTrailChangesInvalidateTheProjectedMaskOnTheSameRenderer)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const C::TrailProjection published{ 123, 256 };
        site.ProjectedTrails = published;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, Request()));
        EXPECT_EQ(site.ProjectedTrails, published);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(site.ProjectedTrails, published);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Branch(*m_Scene)));
        EXPECT_EQ(site.ProjectedTrails, C::TrailProjection{});
        site.ProjectedTrails = published;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(site.ProjectedTrails, C::TrailProjection{});
        site.ProjectedTrails = published;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{}));
        EXPECT_EQ(site.ProjectedTrails, C::TrailProjection{});
    }

    TEST_F(KestrelTrails, BranchAndRejoinSurviveSaveUndoAndRefund)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto cash = Cash(*m_Scene);
        const auto main = DrawRun(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, main));
        const auto branch = Branch(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, branch));
        EXPECT_EQ(Cash(*m_Scene), cash - main.QuotedCost - branch.QuotedCost);
        const auto* network = Trails::Find(*m_Scene);
        ASSERT_TRUE(network);
        EXPECT_EQ(network->GetGraph(), network->BuildGraph());
        EXPECT_EQ(network->GetGraph().Nodes.at(2).Outgoing.size(), 2u);
        EXPECT_EQ(network->GetGraph().Nodes.at(3).Incoming.size(), 2u);
        EXPECT_EQ(network->GetGraph().Segments.size(), 5u);
        EXPECT_EQ(network->GetPistes().at(2).Name.ToView(), "Shortcut");
        const auto& piste = network->GetPistes().at(1);
        EXPECT_EQ(piste.Assessed.ToView(), "kestrel.piste_rule.eu_blue");
        EXPECT_EQ(piste.Advertised.ToView(), "kestrel.piste_rule.eu_red");
        EXPECT_EQ(piste.Current.ToView(), piste.Assessed.ToView());
        EXPECT_EQ(network->GetCorridors().at(1).Samples[5].Width, 700u);
        EXPECT_FALSE(network->FindPath({ 1, 4 }, Trails::MakeAvailabilitySnapshot(*m_Scene, *network)));
        ExpectRefusal(*m_Scene, C::kUndo, 1, "starts or ends here");
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(Cash(*m_Scene), cash - main.QuotedCost);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetGraph().Segments.size(), 3u);
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, { 90, 100 }));
        EXPECT_FALSE(C::IsForestCleared(*m_Scene, { 130, 150 }));
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(saved.empty());
        const auto digest = StateDigest::Compute(*m_Scene);
        ++site.Records[1].Trail.WidthsCm[1];
        EXPECT_NE(StateDigest::Compute(*m_Scene), digest) << "even the undone design affects a later redo";
        --site.Records[1].Trail.WidthsCm[1];
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_EQ(StateDigest::Compute(*copy), digest);
        for (auto scene : { m_Scene, copy })
        {
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kRedo, C::ObjectCommand{}));
            EXPECT_EQ(Trails::Find(*scene)->GetPistes().at(2).Name.ToView(), "Shortcut");
            EXPECT_TRUE(C::IsForestCleared(*scene, { 130, 150 }));
            EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*scene)), "");
        }
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelTrails, ExclusionRemovesOnlyCorridorTreesAndUndoRestoresTheirCells)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        const auto forest = [&]()
        {
            TArray<u8> weights;
            EXPECT_TRUE(C::BuildTrailExclusion(*m_Scene, site, 256, weights));
            FoliagePlacement::MaskSnapshot masks;
            masks.Resolution = 256;
            auto& plane = masks.Planes[C::kTrailExclusionChannel / 4];
            plane.Init(0, 256 * 256 * 4);
            FoliagePlacement::ApplyExclusion(masks, C::kTrailExclusionChannel, weights);
            FoliageLayer layer;
            layer.Density = 0.25f;
            layer.ExclusionSplatmapChannel = C::kTrailExclusionChannel;
            TArray<f32> heights;
            heights.Init(0.0f, 4);
            TArray<FoliagePlacement::Placement> trees;
            FoliagePlacement::GenerateLayer(layer, 0, heights, 2, masks, 256, 256, 64, trees);
            return trees;
        };
        const auto before = forest();
        ASSERT_GT(before.Num(), 0);
        const auto cash = Cash(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const auto after = forest();
        EXPECT_LT(after.Num(), before.Num());
        EXPECT_GT(after.Num(), before.Num() / 2);
        EXPECT_FALSE(C::IsForestCleared(*m_Scene, { 40, 105 }));
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, { 220, 105 }));
        for (const auto& tree : after)
        {
            const auto p = tree.m_Row.PositionScale;
            ASSERT_FALSE(p.x > 40 && p.x < 220 && std::abs(p.z - 100.0f) < 2.0f);
        }
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(Cash(*m_Scene), cash);
        EXPECT_TRUE(Trails::Find(*m_Scene)->GetPistes().empty());
        const auto restored = forest();
        ASSERT_EQ(before.Num(), restored.Num());
        for (i32 i = 0, count = before.Num(); i < count; ++i)
        {
            ASSERT_EQ(before[i].m_CellX, restored[i].m_CellX);
            ASSERT_EQ(before[i].m_CellZ, restored[i].m_CellZ);
        }
    }

    TEST_F(KestrelTrails, AParentScaleAndParcelYawKeepTheClearingInWorldMetres)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto parent = m_Scene->CreateEntity("Stretched parent");
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        terrain->SetParent(parent);
        auto& scale = parent.GetComponent<TransformComponent>();
        auto& yaw = terrain->GetComponent<TransformComponent>();
        scale.Scale = { 2, 1, 1 };
        yaw.SetRotationEuler({ 0.0f, glm::radians(30.0f), 0.0f });
        const auto model = scale.GetTransform() * yaw.GetTransform();
        const auto world = [&](f32 x, f32 z)
        {
            const auto p = model * glm::vec4(x, 0.0f, z, 1.0f);
            return glm::vec2(p.x, p.z);
        };
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        auto run = DrawRun(*m_Scene);
        run.Count = 2;
        for (u32 i = 0; i < 2; ++i)
        {
            const auto p = world(i ? 180.0f : 40.0f, 100.0f);
            run.Points[i] = { static_cast<i32>(std::lround(100.0f * p.x)), static_cast<i32>(std::lround(100.0f * p.y)) };
            run.WidthsCm[i] = 1060;
        }
        run.QuotedCost = C::GetTrailPreview(*m_Scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        TArray<u8> weights;
        ASSERT_TRUE(C::BuildTrailExclusion(*m_Scene, site, 256, weights));
        ASSERT_EQ(weights.Num(), 256 * 256);
        // A 4.5-cell offset is 4.99 m perpendicular to the transformed
        // centre line. Treating the axes as orthogonal gives 5.95 m.
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, world(100.5f, 104.5f)));
        EXPECT_EQ(weights[104 * 256 + 100], 255);
        EXPECT_FALSE(C::IsForestCleared(*m_Scene, world(100.5f, 105.5f)));
        // The mask covers texel footprints: half width 5.3 m plus the 1.38 m
        // centre-to-corner reach of this sheared texel. Row 105's centre is
        // 6.10 m out (7.27 m with orthogonal axes), row 106's 7.21 m.
        EXPECT_EQ(weights[105 * 256 + 100], 255);
        EXPECT_EQ(weights[106 * 256 + 100], 0);
    }

    // PR #2034 review: foliage applies one texel to every root inside it, so a
    // root the corridor covers must never read a texel whose centre it misses.
    TEST_F(KestrelTrails, EveryClearedRootReadsAFullyExcludedTexel)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        auto run = DrawRun(*m_Scene);
        run.Count = 3;
        run.Points = { Trails::Point{ 4000, 10020 }, { 12000, 10020 }, { 18000, 12000 } };
        run.WidthsCm = { 600, 600, 1400 };
        run.QuotedCost = C::GetTrailPreview(*m_Scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        TArray<u8> weights;
        ASSERT_TRUE(C::BuildTrailExclusion(*m_Scene, site, 256, weights));
        ASSERT_EQ(weights.Num(), 256 * 256);
        // A 3 m half width around z = 100.2 covers z = 103.1; the texel row
        // holding it has its centre at 103.5, outside the corridor.
        ASSERT_TRUE(C::IsForestCleared(*m_Scene, { 100.5f, 103.1f }));
        EXPECT_EQ(weights[103 * 256 + 100], 255);
        i32 checked = 0;
        for (f32 x = 30.05f; x < 200.0f; x += 2.3f)
        {
            for (f32 z = 94.05f; z < 130.0f; z += 0.1f)
            {
                if (!C::IsForestCleared(*m_Scene, { x, z }))
                    continue;
                ++checked;
                const auto texel = static_cast<i32>(z) * 256 + static_cast<i32>(x);
                ASSERT_EQ(weights[texel], 255) << "root (" << x << ", " << z << ") is cleared but its texel is not";
            }
        }
        EXPECT_GT(checked, 1000);
        EXPECT_EQ(weights[110 * 256 + 60], 0) << "the padding stays within a texel of the corridor";
    }

    TEST_F(KestrelTrails, SupportingAnExistingPisteCannotInvalidateItsProfile)
    {
        SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const auto before = StateDigest::Compute(*m_Scene);
        const auto grade = Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 100, 100, 8, 1.0f, C::SiteUse{ 1 });
        const auto result = Submit(*m_Scene, C::kPlace, grade);
        EXPECT_FALSE(result.Accepted);
        EXPECT_NE(result.Reason.find("A piste runs over this ground"), std::string::npos) << result.Reason;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
    }

    TEST_F(KestrelTrails, BadGeometryAndStaleQuotesLeaveNoPartialConstruction)
    {
        SetupConstructionSite(*m_Scene);
        auto trail = DrawRun(*m_Scene);
        trail.From = 404;
        Refuses(*m_Scene, trail, "has moved or is gone");
        trail.From = 0;
        trail.WidthsCm[1] = 100;
        Refuses(*m_Scene, trail, "narrower");
        trail.WidthsCm[1] = 800;
        trail.Name = {};
        Refuses(*m_Scene, trail, "name");
        trail = DrawRun(*m_Scene);
        ++trail.QuotedCost;
        EXPECT_FALSE(Submit(*m_Scene, Trails::kBuildTrail, trail).Accepted);
        --trail.QuotedCost;
        const auto first = Submit(*m_Scene, Trails::kBuildTrail, trail);
        const auto duplicate = Submit(*m_Scene, Trails::kBuildTrail, trail);
        ASSERT_TRUE(first.Accepted && duplicate.Accepted);
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto outcome = m_Scene->GetGameState().Commands.GetOutcome(duplicate.Id);
        EXPECT_NE(outcome.Reason.find("runs into"), std::string::npos) << outcome.Reason;
        EXPECT_EQ(C::Find(*m_Scene)->Records.Num(), 1);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().size(), 1u);
        EXPECT_EQ(Cash(*m_Scene), 1'000'000 - trail.QuotedCost);
    }

    TEST_F(KestrelTrails, StationJoinAndConstructionOwnershipSurviveLowLevelEdits)
    {
        SetupConstructionSite(*m_Scene);
        auto run = DrawRun(*m_Scene);
        const auto lift = Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { 40, 20 }, { 40, 100 } }, 4.0f);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, lift));
        const Trails::Node station{ 81, run.Points[0], Trails::NodeKind::LiftStation, 1 };
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kEditNode, station));
        Refuses(*m_Scene, run, "A station of the rope tow is in the way");
        run.From = station.Key;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        ExpectRefusal(*m_Scene, C::kUndo, 1, "starts or ends here");
        const auto* network = Trails::Find(*m_Scene);
        ASSERT_TRUE(network);
        EXPECT_EQ(network->GetGraph().Nodes.at(station.Key).Outgoing.size(), 1u);
        const auto remove = Submit(*m_Scene, Trails::kRemove, Trails::Removal{ 1, Trails::ElementKind::Piste });
        EXPECT_FALSE(remove.Accepted);
        EXPECT_NE(remove.Reason.find("construction"), std::string::npos);
        Trails::CorridorEdit unpaid;
        const auto& original = network->GetCorridors().at(1);
        unpaid.Edge = original.Edge;
        unpaid.Edge.Key = 999;
        unpaid.SampleCount = 2;
        unpaid.Samples[0] = original.Samples[0];
        unpaid.Samples[1] = original.Samples.Last();
        EXPECT_FALSE(Submit(*m_Scene, Trails::kEditCorridor, unpaid).Accepted);
        unpaid.Edge.ConstructionObject = 0;
        const auto unbound = Submit(*m_Scene, Trails::kEditCorridor, unpaid);
        EXPECT_FALSE(unbound.Accepted);
        EXPECT_NE(unbound.Reason.find("construction"), std::string::npos);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        ASSERT_EQ(Trails::Find(*m_Scene)->GetNodes().size(), 1u);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetNodes().at(81).Kind, Trails::NodeKind::LiftStation);
    }

    TEST_F(KestrelTrails, GenericEditsCannotDisconnectOrCrossAnAuthoredRoute)
    {
        SetupConstructionSite(*m_Scene);
        const auto addNode = [&](Trails::Id id, i32 x, i32 z, Trails::NodeKind kind = Trails::NodeKind::Access)
        { Apply(*m_Scene, Trails::kEditNode, Trails::Node{ id, { x, z }, kind }); };
        const auto corridor = [&](Trails::Id id, Trails::Id from, Trails::Id to)
        {
            const auto& nodes = Trails::Find(*m_Scene)->GetNodes();
            Trails::CorridorEdit edit;
            edit.Edge = { id, from, to, 10, 60 };
            edit.SampleCount = 2;
            edit.Samples[0] = { nodes.at(from).Position, 0, 400 };
            edit.Samples[1] = { nodes.at(to).Position, 0, 400 };
            return edit;
        };
        addNode(10, 4000, 10000, Trails::NodeKind::Junction);
        addNode(11, 500, 10000);
        addNode(12, 4000, 6000);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kEditCorridor, corridor(1, 11, 10)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kEditCorridor, corridor(2, 12, 10)));
        auto run = DrawRun(*m_Scene);
        run.From = 10;
        run.QuotedCost = C::GetTrailPreview(*m_Scene, run).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kRemove, Trails::Removal{ 2, Trails::ElementKind::Segment }));

        addNode(40, 13000, 7000);
        addNode(41, 13000, 13000);
        addNode(42, 17000, 7000);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kEditCorridor, corridor(50, 40, 42)));
        const auto before = StateDigest::Compute(*m_Scene);
        const auto last = Submit(*m_Scene, Trails::kRemove, Trails::Removal{ 1, Trails::ElementKind::Segment });
        EXPECT_FALSE(last.Accepted);
        EXPECT_NE(last.Reason.find("only way on"), std::string::npos) << last.Reason;
        EXPECT_FALSE(Submit(*m_Scene, Trails::kEditCorridor, corridor(1, 40, 42)).Accepted);
        for (const auto id : { 50u, 51u })
        {
            const auto crossing = Submit(*m_Scene, Trails::kEditCorridor, corridor(id, 40, 41));
            EXPECT_FALSE(crossing.Accepted);
            EXPECT_NE(crossing.Reason.find("without a junction"), std::string::npos) << crossing.Reason;
        }
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);

        // A second constructed feeder lets the original free one go, but
        // then removing that construction would disconnect the first run.
        auto feeder = DrawRun(*m_Scene);
        feeder.Count = 2;
        feeder.To = 10;
        feeder.Points = { Trails::Point{ 4000, 2000 }, { 4000, 10000 } };
        feeder.Name = {};
        feeder.Name[0] = 'B';
        feeder.QuotedCost = C::GetTrailPreview(*m_Scene, feeder).Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, feeder));
        const auto undoable = [&]
        {
            const auto values = m_Scene->GetGameState().Views.GetColumn<u32>(C::kHistoryView, "Undoable");
            return values.empty() ? ~0u : values[0];
        };
        EXPECT_EQ(undoable(), 1u) << "the feeder can go while the free corridor still feeds the junction";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kRemove, Trails::Removal{ 1, Trails::ElementKind::Segment }));
        ExpectRefusal(*m_Scene, C::kUndo, 2, "only way on");

        // PR #2034 review: a network-only edit refreshes the count, and an
        // automatic undo passes over the feeder the network still needs.
        EXPECT_EQ(undoable(), 0u);
        const auto automatic = Submit(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_FALSE(automatic.Accepted);
        EXPECT_NE(automatic.Reason.find("something else needs it"), std::string::npos) << automatic.Reason;

        // Editing the feeder succeeds when the replacement keeps feeding the junction,
        // and is refused if the replacement disconnects it.
        auto rename = feeder;
        rename.Edit = 2;
        rename.Name = {};
        std::ranges::copy(std::string_view("Feeder Renamed"), rename.Name.begin());
        const auto renameQuote = C::GetTrailPreview(*m_Scene, rename);
        ASSERT_TRUE(renameQuote.Verdict.Accepted) << renameQuote.Verdict.Reason;
        rename.QuotedCost = renameQuote.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, rename));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(2).Name.ToView(), "Feeder Renamed");

        auto detach = rename;
        detach.To = 0;
        detach.Points[1] = { 4000, 9000 };
        detach.QuotedCost = C::GetTrailPreview(*m_Scene, detach).Cost;
        Refuses(*m_Scene, detach, "only way on");
        ExpectRefusal(*m_Scene, C::kUndo, 2, "only way on");
    }

    TEST_F(KestrelTrails, GuestOccupancyBlocksEditingUndoingAndDemolishingAPiste)
    {
        SetupConstructionSite(*m_Scene);
        auto run = DrawRun(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        const auto* site = C::Find(*m_Scene);
        ASSERT_NE(site, nullptr);
        ASSERT_EQ(site->Records.Num(), 1);
        const Trails::Id segment = site->Records[0].Trail.FirstSegment;
        ASSERT_NE(segment, 0u);

        auto& guests = Guests::Ensure(*m_Scene);
        guests.Occupancy[segment] = 1;

        auto edit = run;
        edit.Edit = 1;
        edit.Name = {};
        std::ranges::copy(std::string_view("Clear Ridge"), edit.Name.begin());
        Refuses(*m_Scene, edit, "wait until they are down");
        ExpectRefusal(*m_Scene, C::kUndo, 1, "wait until they are down");

        // Opening and closing preserves the occupancy check for paid edits and demolition.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ 1 }));
        Refuses(*m_Scene, edit, "wait until they are down");
        ExpectRefusal(*m_Scene, C::kDemolish, 1, "wait until they are down");

        guests.Occupancy.erase(segment);
        const auto quote = C::GetTrailPreview(*m_Scene, edit);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        edit.QuotedCost = quote.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, edit));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(1).Name.ToView(), "Clear Ridge");
    }

    TEST_F(KestrelTrails, RegionalRulesAssessTheSameThirtyPercentDescentDifferently)
    {
        namespace fs = std::filesystem;
        const auto dir = FreshTempDir("RegionalTrail");
        fs::create_directories(dir / "Assets");
        std::ofstream(dir / "Kestrel.oloproj") << "Project:\n  Name: Regional\n  GameModule: Kestrel\n  AssetDirectory: Assets\n"
                                                  "  StartScene: \"\"\n  ScriptModulePath: \"\"\n";
        for (auto file : { "PisteRules.olocontent", "Works.olocontent" })
            fs::copy_file(ProjectDirectory() / "Assets" / "Content" / file, dir / "Assets" / file);
        std::ofstream(dir / "Assets" / "Diamond.olocontent")
            << "Definitions:\n"
               "  - {Type: PisteRule, Id: kestrel.piste_rule.square, SchemaVersion: 2, Convention: Diamond, Name: Square, Rank: 1, MaxGradientPercent: 30}\n"
               "  - {Type: PisteRule, Id: kestrel.piste_rule.double, SchemaVersion: 2, Convention: Diamond, Name: Double black, Rank: 2, MaxGradientPercent: 80}\n";
        const auto path = dir / "slope.pgm";
        std::ofstream(path, std::ios::binary) << "P5\n2 2\n255\n"
                                              << '\xff' << '\0' << '\xff' << '\0';
        ASSERT_TRUE(Project::Load(dir / "Kestrel.oloproj"));
        m_Scene = Scene::Create();
        m_Scene->SetRenderingEnabled(false);
        m_Scene->PinGameContent();
        Project::RestoreActive(m_Project, m_Assets);
        CreateConstructionSite(*m_Scene);
        auto& terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId))->GetComponent<TerrainComponent>();
        terrain.m_HeightmapPath = path.string();
        terrain.m_HeightScale = 76.8f;
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        auto run = DrawRun(*m_Scene);
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
        Refuses(*m_Scene, run, "too steep here for Blue");
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        const auto red = C::GetTrailPreview(*m_Scene, run);
        ASSERT_TRUE(red.Verdict.Accepted) << red.Verdict.Reason;
        EXPECT_NEAR(red.Gradient, 30.0, 0.001);
        EXPECT_EQ(red.Assessed, "Red");
        Overlays::Description legend;
        std::string reason;
        ASSERT_TRUE(Overlays::Describe(*m_Scene, Overlays::Kind::Slope, legend, reason, run.Advertised.Value)) << reason;
        EXPECT_EQ(legend.Legend.Classes.Num(), 4);
        EXPECT_EQ(legend.Legend.Title, "Steepness");
        EXPECT_NE(legend.Legend.Classes[1].Label.ToView().find("Red"), std::string_view::npos) << "the grades of the region the run is signed in";
        run.Advertised = ContentRef::FromId("kestrel.piste_rule.double");
        const auto square = C::GetTrailPreview(*m_Scene, run);
        ASSERT_TRUE(square.Verdict.Accepted) << square.Verdict.Reason;
        EXPECT_EQ(square.Assessed, "Square");
        ASSERT_TRUE(Overlays::Describe(*m_Scene, Overlays::Kind::Slope, legend, reason, run.Advertised.Value)) << reason;
        EXPECT_EQ(legend.Legend.Classes.Num(), 3);
        EXPECT_NE(legend.Legend.Classes[0].Label.ToView().find("Square"), std::string_view::npos);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, run));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(1).Assessed.ToView(), "kestrel.piste_rule.square");
    }

    TEST_F(KestrelTrails, BranchCanStartAndEndAnywhereAlongAnExistingOpenPisteAndUndoRestoresIt)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        // Build and open the main piste (40..220 along X at Z=100; vertices at 40, 90, 170, 220).
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const u64 mainId = site.Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ mainId }));
        ASSERT_EQ(site.Records[0].Status, C::Lifecycle::Green);
        const i64 mainPaid = site.Records[0].Paid;
        const auto mainName = site.Records[0].Trail.Name;
        const auto cashBeforeBranch = Cash(*m_Scene);
        const auto graphBeforeBranch = Trails::Find(*m_Scene)->GetGraph();
        const auto segmentsBeforeBranch = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments;

        // Snap to two interior points on the long middle segment (90..170 at Z=100), far from vertices.
        glm::vec3 startHit{ 110.0f, 0.0f, 102.0f };
        const Trails::Id startSnap = Trails::SnapTrailPoint(*m_Scene, startHit);
        ASSERT_NE(startSnap, 0u);
        ASSERT_NE(startSnap & Trails::kCorridorSnapFlag, 0u) << "must snap to corridor interior";
        EXPECT_NEAR(startHit.x, 110.0f, 0.5f);
        EXPECT_NEAR(startHit.z, 100.0f, 0.5f);

        glm::vec3 endHit{ 150.0f, 0.0f, 98.0f };
        const Trails::Id endSnap = Trails::SnapTrailPoint(*m_Scene, endHit);
        ASSERT_NE(endSnap, 0u);
        ASSERT_NE(endSnap & Trails::kCorridorSnapFlag, 0u);
        EXPECT_EQ(endSnap, startSnap) << "a piste goes by its first segment, which every split leaves";
        EXPECT_NEAR(endHit.x, 150.0f, 0.5f);
        EXPECT_NEAR(endHit.z, 100.0f, 0.5f);

        // Build a branch starting at x=110 and rejoining the same segment at x=150.
        Trails::TrailCommand branch;
        branch.Work = ContentRef::FromId("kestrel.work.trail");
        branch.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        branch.From = startSnap;
        branch.To = endSnap;
        branch.Count = 3;
        branch.Points = {
            Trails::Point{ static_cast<i32>(std::lround(startHit.x * 100.0f)), static_cast<i32>(std::lround(startHit.z * 100.0f)) },
            Trails::Point{ 13000, 14000 },
            Trails::Point{ static_cast<i32>(std::lround(endHit.x * 100.0f)), static_cast<i32>(std::lround(endHit.z * 100.0f)) }
        };
        branch.WidthsCm = { 800, 800, 800 };
        std::ranges::copy(std::string_view("Mid Branch"), branch.Name.begin());
        const auto preview = C::GetTrailPreview(*m_Scene, branch);
        ASSERT_TRUE(preview.Verdict.Accepted) << preview.Verdict.Reason;
        branch.QuotedCost = preview.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, branch));
        const u64 branchId = site.Records.Last().Id;

        // Old piste keeps name, price, and Green open state.
        EXPECT_EQ(site.Records[0].Status, C::Lifecycle::Green);
        EXPECT_EQ(site.Records[0].Paid, mainPaid);
        EXPECT_EQ(site.Records[0].Trail.Name, mainName);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments.Num(), 5);

        // Save/load round-trip preserves the split network.
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene));
        loaded->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));

        // Undo the branch heals the old piste's split back to its original segments and restores cash.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ branchId }));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments, segmentsBeforeBranch);
        EXPECT_EQ(Trails::Find(*m_Scene)->GetGraph(), graphBeforeBranch);
        EXPECT_EQ(Cash(*m_Scene), cashBeforeBranch);
        EXPECT_EQ(site.Records[0].Status, C::Lifecycle::Green);
        EXPECT_EQ(site.Records[0].Paid, mainPaid);
        EXPECT_EQ(site.Records[0].Trail.Name, mainName);

        // Redo re-splits the old piste cleanly.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments.Num(), 5);
    }

    TEST_F(KestrelTrails, OpenEndOfExistingPisteConnectsToNewStationInTwoPoints)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const u64 mainId = site.Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ mainId }));
        const i64 mainPaid = site.Records[0].Paid;

        // Snap to the open end of the existing piste (220, 100) and extend to a new point (250, 100).
        glm::vec3 endHit{ 221.0f, 0.0f, 100.0f };
        const Trails::Id endNode = Trails::SnapTrailPoint(*m_Scene, endHit);
        ASSERT_NE(endNode, 0u);
        EXPECT_EQ(endNode & Trails::kCorridorSnapFlag, 0u) << "snaps directly to the open end node";

        Trails::TrailCommand ext;
        ext.Work = ContentRef::FromId("kestrel.work.trail");
        ext.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
        ext.From = endNode;
        ext.Count = 2;
        ext.Points = {
            Trails::Point{ static_cast<i32>(std::lround(endHit.x * 100.0f)), static_cast<i32>(std::lround(endHit.z * 100.0f)) },
            Trails::Point{ 25000, 10000 }
        };
        ext.WidthsCm = { 1200, 1200 };
        std::ranges::copy(std::string_view("Station Link"), ext.Name.begin());
        const auto preview = C::GetTrailPreview(*m_Scene, ext);
        ASSERT_TRUE(preview.Verdict.Accepted) << preview.Verdict.Reason;
        ext.QuotedCost = preview.Cost;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, ext));

        EXPECT_EQ(site.Records[0].Status, C::Lifecycle::Green);
        EXPECT_EQ(site.Records[0].Paid, mainPaid);
    }

    namespace
    {
        // A loop of 40 m beside the run of DrawRun, both ends between two of its points.
        Trails::TrailCommand Loop(const Scene& scene, f32 from, f32 to, i32 outZ, std::string_view name, u64 edit = 0)
        {
            glm::vec3 start{ from, 0.0f, 101.0f }, end{ to, 0.0f, 99.0f };
            Trails::TrailCommand loop;
            loop.Edit = edit;
            loop.Work = ContentRef::FromId("kestrel.work.trail");
            loop.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            loop.From = Trails::SnapTrailPoint(scene, start, edit);
            loop.To = Trails::SnapTrailPoint(scene, end, edit);
            EXPECT_TRUE((loop.From & Trails::kCorridorSnapFlag) && (loop.To & Trails::kCorridorSnapFlag));
            const auto cm = [](f32 metres)
            { return static_cast<i32>(std::lround(metres * 100.0f)); };
            loop.Count = 3;
            loop.Points = { Trails::Point{ cm(start.x), cm(start.z) }, { cm(0.5f * (from + to)), outZ }, { cm(end.x), cm(end.z) } };
            loop.WidthsCm = { 800, 800, 800 };
            std::ranges::copy(name, loop.Name.begin());
            loop.QuotedCost = C::GetTrailPreview(scene, loop).Cost;
            return loop;
        }

        // Every segment with its centreline, in text, to compare.
        std::string Lines(const Scene& scene)
        {
            std::string text;
            for (const auto& [id, corridor] : Trails::Find(scene)->GetCorridors())
            {
                text += std::format("{}:{}>{} of {}:", id, corridor.Edge.From, corridor.Edge.To, corridor.Edge.ConstructionObject);
                for (const auto& sample : corridor.Samples)
                    text += std::format(" {},{},{}", sample.Position.X, sample.Position.Z, sample.Width);
                text += '\n';
            }
            for (const auto& [id, node] : Trails::Find(scene)->GetNodes())
                text += std::format("{} at {},{} of {}\n", id, node.Position.X, node.Position.Z, node.ConstructionObject);
            return text;
        }

        // Where the run's part `segment` has somebody at that second, in metres along X.
        f64 SkiedTo(const Scene& scene, const Guests::Guest& guest, u64 now)
        {
            const auto& samples = Trails::Find(scene)->GetCorridors().at(guest.Where).Samples;
            const f64 share = static_cast<f64>(now - guest.Since) / static_cast<f64>(guest.WakeAt - guest.Since);
            return 0.01 * std::lerp(static_cast<f64>(samples[0].Position.X), static_cast<f64>(samples.Last().Position.X), share);
        }
    } // namespace

    TEST_F(KestrelTrails, AnOpenPisteStaysOpenAllTheWayWhileAPisteIsBuiltOffItsMiddle)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const u64 run = site.Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ run }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 110.0f, 150.0f, 14000, "Loop")));
        ASSERT_EQ(site.Records.Last().Status, C::Lifecycle::Red);

        // Every part of the open run and both of its ends answer to the run, not to the piste still being built.
        const auto& network = *Trails::Find(*m_Scene);
        const auto& parts = network.GetPistes().at(site.Records[0].Trail.Piste).Segments;
        ASSERT_EQ(parts.Num(), 5);
        for (const Trails::Id part : parts)
        {
            const auto& edge = network.GetCorridors().at(part).Edge;
            for (const u64 owner : { edge.ConstructionObject, network.GetNodes().at(edge.From).ConstructionObject, network.GetNodes().at(edge.To).ConstructionObject })
            {
                EXPECT_EQ(owner, run);
                const auto gate = C::QueryAvailability(*m_Scene, owner);
                EXPECT_TRUE(gate && gate->AcceptsOrdinaryGuests());
            }
        }
    }

    TEST_F(KestrelTrails, TwoPistesOffOneRunAreTakenBackInEitherOrderAndBuiltAgainTheSame)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const auto alone = Lines(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 103.0f, 125.0f, 12500, "Left")));
        const u64 left = site.Records.Last().Id;
        const auto one = Lines(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 138.0f, 157.0f, 7800, "Right")));
        const u64 right = site.Records.Last().Id;
        const auto both = Lines(*m_Scene);

        // The last one first, and both again: with the same segments, which saves and orders name.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ right }));
        EXPECT_EQ(Lines(*m_Scene), one);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ left }));
        EXPECT_EQ(Lines(*m_Scene), alone);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        EXPECT_EQ(Lines(*m_Scene), one);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        EXPECT_EQ(Lines(*m_Scene), both);

        // The first one first: the second keeps its place on the run.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ left }));
        EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments.Num(), 5);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ right }));
        EXPECT_EQ(Lines(*m_Scene), alone);
    }

    TEST_F(KestrelTrails, GuestsOnARunKeepTheirPlaceAndPaceWhenAPisteJoinsItAndWhenItGoesAgain)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, 1200));
        const auto loop = Loop(*m_Scene, 110.0f, 150.0f, 14000, "Loop");
        ASSERT_TRUE(C::GetTrailPreview(*m_Scene, loop).Verdict.Accepted) << C::GetTrailPreview(*m_Scene, loop).Verdict.Reason;

        // Four on the part from x = 90 to 170, a metre a second: before, between and after the two joins.
        const auto middle = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments[1];
        auto& guests = Guests::Ensure(*m_Scene);
        guests.Present.Reset();
        constexpr std::array<u64, 4> kGone{ 10, 30, 50, 70 };
        for (const u64 gone : kGone)
        {
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | (100 + gone);
            guest.Act = Guests::Activity::Skiing;
            guest.Where = middle;
            guest.Destination = Trails::Find(*m_Scene)->GetCorridors().at(middle).Edge.To;
            guest.Since = 1200 - gone;
            guest.WakeAt = guest.Since + 80;
            guests.Present.Add(guest);
        }
        ++guests.Revision;
        const auto before = guests.Present;
        // What a second of skiing costs is counted once: in its needs already, or still to come from Since on.
        const auto countedOnce = [&]
        {
            for (i32 i = 0; i < guests.Present.Num(); ++i)
            {
                const auto& guest = guests.Present[i];
                EXPECT_EQ(guest.Day.Hunger + (1200 - guest.Since), kGone[static_cast<sizet>(i)]) << i;
                EXPECT_EQ(guest.Day.Fatigue + 5 * (1200 - guest.Since), 5 * kGone[static_cast<sizet>(i)]) << i;
            }
        };

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, loop));
        const auto& parts = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments;
        ASSERT_EQ(parts.Num(), 5);
        ASSERT_EQ(guests.Present.Num(), 4);
        constexpr std::array kPart{ 1, 2, 2, 3 };
        for (i32 i = 0; i < 4; ++i)
        {
            SCOPED_TRACE(i);
            const auto& guest = guests.Present[i];
            const auto& corridor = Trails::Find(*m_Scene)->GetCorridors().at(guest.Where);
            EXPECT_EQ(guest.Where, parts[kPart[static_cast<sizet>(i)]]);
            EXPECT_EQ(guest.Destination, corridor.Edge.To);
            EXPECT_NEAR(SkiedTo(*m_Scene, guest, 1200), 90.0 + static_cast<f64>(kGone[static_cast<sizet>(i)]), 1.01);
            const f64 metres = 0.01 * (corridor.Samples.Last().Position.X - corridor.Samples[0].Position.X);
            EXPECT_NEAR(static_cast<f64>(guest.WakeAt - guest.Since), metres, 1.01) << "a metre a second, as before";
            EXPECT_EQ(guests.Occupancy.at(guest.Where), kPart[static_cast<sizet>(i)] == 2 ? 2u : 1u);
        }
        countedOnce();

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        ASSERT_EQ(guests.Present.Num(), 4);
        for (i32 i = 0; i < 4; ++i)
        {
            EXPECT_EQ(guests.Present[i].Where, middle);
            EXPECT_EQ(guests.Present[i].Destination, before[i].Destination);
            EXPECT_NEAR(static_cast<f64>(guests.Present[i].Since), static_cast<f64>(before[i].Since), 2.0);
            EXPECT_NEAR(static_cast<f64>(guests.Present[i].WakeAt), static_cast<f64>(before[i].WakeAt), 2.0);
        }

        countedOnce();

        // Somebody who lies there is found at a share of the run's length.
        guests.Present[1].Day.Injured = Guests::kDown;
        Refuses(*m_Scene, loop, "hurt skier");
    }

    TEST_F(KestrelTrails, AGuestWithABreatherOnItsRunKeepsItsPlaceWhenAPisteJoinsIt)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, 1200));
        const auto middle = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments[1];
        auto& guests = Guests::Ensure(*m_Scene);
        guests.Present.Reset();
        // On the part from x = 90 to 170, a metre a second: on the way to the breather, in it, and ten seconds after it.
        constexpr u32 kHunger = 1'000, kSpent = 1'000;
        std::vector<f64> places;
        for (u64 i = 0; i < 24; ++i)
        {
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | (100 + i);
            guest.Act = Guests::Activity::Skiing;
            guest.Where = middle;
            guest.Destination = Trails::Find(*m_Scene)->GetCorridors().at(middle).Edge.To;
            guest.Day.Hunger = kHunger;
            guest.Day.Fatigue = 5 * kHunger;
            guest.Day.Spent = kSpent;
            guest.Day.Standing = std::array{ Guests::Halt::OffLift, Guests::Halt::Breather, Guests::Halt::AfterBreather }[i % 3];
            const u64 first = 80 * Guests::BreatherPermille(guest) / 1'000;
            guest.Since = 1190;
            guest.WakeAt = guest.Since + std::array<u64, 3>{ first, 40, 80 - first }[i % 3];
            places.push_back(std::array<f64, 3>{ 100.0, 90.0 + static_cast<f64>(first), 100.0 + static_cast<f64>(first) }[i % 3]);
            guests.Present.Add(guest);
        }
        ++guests.Revision;

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 110.0f, 150.0f, 14000, "Loop")));
        ASSERT_EQ(guests.Present.Num(), 24);
        i32 takenBack = 0, counted = 0;
        Guests::RoutingCache routing;
        Guests::RefreshRouting(*m_Scene, routing, 1200);
        for (i32 i = 0; i < guests.Present.Num(); ++i)
        {
            SCOPED_TRACE(i);
            const auto& guest = guests.Present[i];
            EXPECT_EQ(guest.Day.Standing, Guests::Halt::None) << "the place of its breather was one of the whole part";
            EXPECT_EQ(guest.Destination, Trails::Find(*m_Scene)->GetCorridors().at(guest.Where).Edge.To);
            // To the second, at the pace it goes on at.
            const auto& samples = Trails::Find(*m_Scene)->GetCorridors().at(guest.Where).Samples;
            const f64 second = 0.01 * (samples.Last().Position.X - samples[0].Position.X) / static_cast<f64>(guest.WakeAt - guest.Since);
            EXPECT_NEAR(SkiedTo(*m_Scene, guest, 1200), places[static_cast<sizet>(i)], second + 1.01);
            // Ten seconds more than it had, in its needs already or still to come.
            EXPECT_EQ(guest.Day.Hunger + (1200 - guest.Since), kHunger + 10);
            if (i % 3 == 1)
                continue;
            EXPECT_EQ(guest.Day.Fatigue + 5 * (1200 - guest.Since), 5 * (kHunger + 10));
            const auto part = std::ranges::find(routing.Segments, guest.Where, &Guests::RoutingSegment::Id);
            ASSERT_NE(part, routing.Segments.end());
            const u32 rank = part->AssessedRank;
            ASSERT_LT(rank, 3u) << "control: easier than an unrated one";
            if (guest.Since > 1190)
            {
                EXPECT_EQ(guest.Day.Spent, Guests::Energy::Load(kSpent, Guests::Energy::RunLevel(guest.Skill, Guests::Tuning::kRankChallenge[rank]), guest.Since - 1190));
                ++counted;
            }
            if (guest.Since < 1185)
            {
                EXPECT_LT(guest.Day.Spent, kSpent) << "it skis that part, and tires on it, again";
                ++takenBack;
            }
        }
        EXPECT_GT(takenBack, 0);
        EXPECT_GT(counted, 0);
    }

    TEST_F(KestrelTrails, APartOfACheckedRunIsCheckedAndTheWholeOnlyWhenAllPartsAre)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        const auto middle = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments[1];
        auto& patrol = Patrol::Ensure(*m_Scene);
        patrol.Started = true;
        patrol.Runs.Reset();
        patrol.Runs.Add({ middle, 500, Patrol::SweepOrder::First, Patrol::SweepState::Swept });
        const auto split = [&]
        {
            auto network = *Trails::Find(*m_Scene);
            return network.GetPistes().at(site.Records[0].Trail.Piste).Segments;
        };

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 110.0f, 150.0f, 14000, "Loop")));
        const auto parts = split();
        for (const i32 i : { 1, 2, 3 })
        {
            const auto* run = Patrol::FindRun(patrol, parts[i]);
            ASSERT_NE(run, nullptr) << i;
            EXPECT_EQ(run->State, Patrol::SweepState::Swept) << i;
            EXPECT_EQ(run->Order, Patrol::SweepOrder::First) << i;
        }
        std::ranges::find(patrol.Runs, parts[3], &Patrol::RunSweep::Segment)->State = Patrol::SweepState::Pending;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        const auto* whole = Patrol::FindRun(patrol, middle);
        ASSERT_NE(whole, nullptr);
        EXPECT_EQ(whole->State, Patrol::SweepState::Pending);
        for (const i32 i : { 2, 3 })
            EXPECT_EQ(Patrol::FindRun(patrol, parts[i]), nullptr) << "the next piste can take this ID, and nobody has checked it";
    }

    TEST_F(KestrelTrails, APatrollerOnARunKeepsItsPlaceAndChecksOnlyWhatItSkis)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, 1200));
        const auto& network = *Trails::Find(*m_Scene);
        const auto parts = [&]
        { return network.GetPistes().at(site.Records[0].Trail.Piste).Segments; };
        const auto middle = parts()[1];
        const auto end = network.GetCorridors().at(middle).Edge.To;
        auto& patrol = Patrol::Ensure(*m_Scene);
        // On the part from x = 90 to 170, a metre a second, and now at x = 120.
        const auto start = [&]
        {
            patrol.Started = true;
            patrol.Runs.Reset();
            patrol.Runs.Add({ middle, 1250, Patrol::SweepOrder::Normal, Patrol::SweepState::Sweeping });
            patrol.Crew.Reset();
            patrol.Crew.Add({ end, 1170, 1250, middle, Patrol::Duty::Sweeping });
        };
        const auto state = [&](Trails::Id segment)
        {
            const auto* run = Patrol::FindRun(patrol, segment);
            return run ? run->State : Patrol::SweepState::Closed;
        };
        const auto standsAt = [&](f64 x)
        {
            const auto& patroller = patrol.Crew[0];
            const auto corridor = network.GetCorridors().find(patroller.Subject);
            ASSERT_NE(corridor, network.GetCorridors().end());
            EXPECT_EQ(patroller.At, corridor->second.Edge.To);
            const auto& samples = corridor->second.Samples;
            const f64 from = 0.01 * samples[0].Position.X, to = 0.01 * samples.Last().Position.X;
            EXPECT_NEAR(from + (to - from) * static_cast<f64>(1200 - patroller.Since) / static_cast<f64>(patroller.Until - patroller.Since), x, 1.01);
            EXPECT_NEAR(static_cast<f64>(patroller.Until - patroller.Since), to - from, 1.01) << "a metre a second, as before";
        };
        const auto loop = Loop(*m_Scene, 110.0f, 150.0f, 14000, "Loop");
        start();
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, loop));
        const auto split = parts();
        ASSERT_EQ(split.Num(), 5);
        EXPECT_EQ(patrol.Crew[0].Subject, split[2]);
        ASSERT_NO_FATAL_FAILURE(standsAt(120.0));
        EXPECT_EQ(state(split[1]), Patrol::SweepState::Swept) << "it has come down all of it";
        EXPECT_EQ(state(split[2]), Patrol::SweepState::Sweeping);
        EXPECT_EQ(Patrol::FindRun(patrol, split[2])->At, patrol.Crew[0].Until);
        EXPECT_EQ(state(split[3]), Patrol::SweepState::Pending);

        // In one piece again, it goes on to the end and has then seen all of it.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        EXPECT_EQ(patrol.Crew[0].Subject, middle);
        ASSERT_NO_FATAL_FAILURE(standsAt(120.0));
        EXPECT_EQ(state(middle), Patrol::SweepState::Sweeping);
        EXPECT_EQ(Patrol::FindRun(patrol, middle)->At, patrol.Crew[0].Until);

        // But not when the part above it was never checked.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        std::ranges::find(patrol.Runs, parts()[1], &Patrol::RunSweep::Segment)->State = Patrol::SweepState::Pending;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        ASSERT_NO_FATAL_FAILURE(standsAt(120.0));
        EXPECT_EQ(state(middle), Patrol::SweepState::Pending);

        // One on its way down the first part only, as the run is made whole again.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        start();
        for (const i32 i : { 2, 3 })
            patrol.Runs.Add({ parts()[i], 0, Patrol::SweepOrder::Normal, Patrol::SweepState::Pending });
        std::ranges::sort(patrol.Runs, {}, &Patrol::RunSweep::Segment);
        patrol.Runs[0].At = 1210;
        patrol.Crew[0] = { network.GetCorridors().at(middle).Edge.To, 1190, 1210, middle, Patrol::Duty::Sweeping };
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        ASSERT_NO_FATAL_FAILURE(standsAt(100.0));
        EXPECT_EQ(state(middle), Patrol::SweepState::Sweeping);
        EXPECT_EQ(Patrol::FindRun(patrol, middle)->At, patrol.Crew[0].Until) << "not checked before it is at the new end";

        // Two on it, and the one below has unchecked snow above it: the sweep is the upper one's.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 0 }));
        const auto both = parts();
        patrol.Runs.Reset();
        patrol.Runs.Add({ both[1], 1210, Patrol::SweepOrder::Normal, Patrol::SweepState::Sweeping });
        patrol.Runs.Add({ both[2], 1230, Patrol::SweepOrder::Normal, Patrol::SweepState::Sweeping });
        patrol.Runs.Add({ both[3], 0, Patrol::SweepOrder::Normal, Patrol::SweepState::Pending });
        std::ranges::sort(patrol.Runs, {}, &Patrol::RunSweep::Segment);
        patrol.Crew.Reset();
        patrol.Crew.Add({ network.GetCorridors().at(both[2]).Edge.To, 1190, 1230, both[2], Patrol::Duty::Sweeping });
        patrol.Crew.Add({ network.GetCorridors().at(both[1]).Edge.To, 1190, 1210, both[1], Patrol::Duty::Sweeping });
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
        EXPECT_EQ(state(middle), Patrol::SweepState::Sweeping);
        EXPECT_EQ(Patrol::FindRun(patrol, middle)->At, patrol.Crew[1].Until);
    }

    TEST_F(KestrelTrails, AJoinBesideAPointOfThePisteLeavesItsLineAsItWas)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        const auto alone = Lines(*m_Scene);
        // The run has a point every five metres from x = 90 on.
        for (const f32 from : { 110.0f, 110.01f, 109.96f, 110.05f, 112.5f })
        {
            SCOPED_TRACE(from);
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, from, 149.98f, 14000, "Loop")));
            EXPECT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments.Num(), 5);
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ site.Records.Last().Id }));
            EXPECT_EQ(Lines(*m_Scene), alone);
        }
    }

    TEST_F(KestrelTrails, GuestsKeepTheirPlaceWhenAJoinMovesAlongTheirRun)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, DrawRun(*m_Scene)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ site.Records[0].Id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, 1200));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, Loop(*m_Scene, 105.0f, 125.0f, 12500, "Loop")));
        const auto parts = Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments;
        // At x = 100 of the part from 90 to 105, a metre a second.
        auto& guests = Guests::Ensure(*m_Scene);
        guests.Present.Reset();
        Guests::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | 100;
        guest.Act = Guests::Activity::Skiing;
        guest.Where = parts[1];
        guest.Destination = Trails::Find(*m_Scene)->GetCorridors().at(parts[1]).Edge.To;
        guest.Since = 1190;
        guest.WakeAt = 1205;
        guests.Present.Add(guest);
        ++guests.Revision;

        const auto moved = Loop(*m_Scene, 138.0f, 157.0f, 12500, "Loop", site.Records.Last().Id);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Trails::kBuildTrail, moved));
        ASSERT_EQ(Trails::Find(*m_Scene)->GetPistes().at(site.Records[0].Trail.Piste).Segments, parts) << "the join took its old IDs";
        const auto& now = guests.Present[0];
        EXPECT_EQ(now.Where, parts[1]);
        EXPECT_NEAR(SkiedTo(*m_Scene, now, 1200), 100.0, 1.01);
        EXPECT_NEAR(static_cast<f64>(now.WakeAt - now.Since), 48.0, 1.01);
    }
} // namespace Kestrel::Tests
