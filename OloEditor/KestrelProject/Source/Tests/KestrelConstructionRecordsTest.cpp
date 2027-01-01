// OLO_TEST_LAYER: Functional

// The generic construction record (#1990): every kind (building, lift, trail,
// grade, clear) goes through the same lifecycle, refunds, dependency-safe undo and
// transactions, with footprints, terrain and forest deltas, asset ids from the
// ledger and binding to the piste network through the availability interface.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;

    namespace
    {
        namespace Shape = C::Shape;

        C::Footprint Polygon(std::initializer_list<glm::vec2> points)
        {
            C::Footprint footprint;
            for (const glm::vec2 point : points)
                footprint.Points.Add(point);
            return footprint;
        }

        C::Footprint Corridor(std::initializer_list<glm::vec2> points, f32 halfWidth)
        {
            C::Footprint footprint = Polygon(points);
            footprint.HalfWidth = halfWidth;
            return footprint;
        }

        // A world whose content is synthetic: one building, one lift type and the
        // three works, at round prices (whole units), so every expected amount
        // below is arithmetic on the fixture, not on the game's tunables.
        class SyntheticContent
        {
          public:
            // Loads the synthetic project and gives `scene` a fresh scene pinned to
            // it: a scene pins its content once, so the fixture's own scene still
            // holds the real project's.
            explicit SyntheticContent(Ref<Scene>& scene)
            {
                m_Directory = FreshTempDir("ConstructionRecords");
                std::filesystem::create_directories(m_Directory / "Assets");
                std::ofstream(m_Directory / "Kestrel.oloproj") << "Project:\n  Name: Kestrel records\n  GameModule: Kestrel\n  AssetDirectory: Assets\n"
                                                                  "  StartScene: \"\"\n  ScriptModulePath: \"\"\n";
                std::ofstream(m_Directory / "Assets" / "Records.olocontent")
                    << "Definitions:\n"
                       "  - Type: Building\n    Id: kestrel.building.hut\n    SchemaVersion: 2\n    Name: Hut\n    MenuOrder: 1\n"
                       "    Size: [7, 4, 7]\n    Cost: 250\n"
                       "  - Type: Building\n    Id: kestrel.building.post\n    SchemaVersion: 2\n    Name: Post\n    MenuOrder: 2\n"
                       "    Size: [0.1, 1, 0.1]\n    Cost: 1\n"
                       "  - Type: LiftType\n    Id: kestrel.lift.test_line\n    SchemaVersion: 6\n    Name: Test line\n    Kind: Surface\n"
                       "    CarrierCapacity: 1\n    RopeSpeed: 2.5\n    CarrierSpacing: 15.0\n    RatedCapacity: 600\n"
                       "    BeginnerLoading: 70\n    IntermediateLoading: 90\n    ExpertLoading: 100\n    UnloadSeconds: 2\n"
                       "    PowerKilowatts: 20\n    EnergyCostPerHour: 1\n    MaintenanceCostPerHour: 1\n    WindSlowKmh: 60\n    WindStopKmh: 80\n    WindSlowPercent: 50\n    BaseCost: 928\n    CostPerMetre: 10\n"
                       "    MaxGradientPercent: 50\n    MinSpanMetres: 10\n    MaxSpanMetres: 150\n    StationRopeHeightMetres: 5\n"
                       "    MinTowerHeightMetres: 5\n    MaxTowerHeightMetres: 10\n    MinRopeClearanceMetres: 1\n    MaxRopeClearanceMetres: 12\n"
                       "    CatenaryMetres: 1000\n    CarrierDropMetres: 2\n    SwingDegrees: 0\n    CrossingClearanceMetres: 3\n"
                       "    MaxTowerSlopePercent: 100\n    CorridorHalfWidthMetres: 2\n    CostPerTower: 0\n"
                       "    StationPadWidthMetres: 4\n    StationPadLengthMetres: 4\n    MaxStationSlopePercent: 50\n"
                       "    BottomClearDownhillMetres: 3\n    BottomClearUphillMetres: 3\n    BottomClearLeftMetres: 3\n    BottomClearRightMetres: 3\n"
                       "    TopClearDownhillMetres: 3\n    TopClearUphillMetres: 3\n    TopClearLeftMetres: 3\n    TopClearRightMetres: 3\n"
                       "  - Type: Work\n    Id: kestrel.work.trail\n    SchemaVersion: 1\n    Name: Trail\n    Kind: Trail\n    BaseCost: 100\n    UnitCost: 2\n"
                       "  - Type: Work\n    Id: kestrel.work.grade\n    SchemaVersion: 1\n    Name: Grading\n    Kind: Grade\n    BaseCost: 200\n    UnitCost: 4\n"
                       "  - Type: Pad\n    Id: kestrel.pad.standard\n    SchemaVersion: 1\n    Name: Level ground\n    Grading: [kestrel.work.grade]\n    Clearing: [kestrel.work.clear]\n"
                       "    MarginMetres: 1\n    MaxBankPercent: 100\n    MaxCutMetres: 3\n    MaxFillMetres: 3\n"
                       "  - Type: Work\n    Id: kestrel.work.clear\n    SchemaVersion: 1\n    Name: Clearing\n    Kind: Clear\n    BaseCost: 50\n    UnitCost: 1\n";
                EXPECT_TRUE(Project::Load(m_Directory / "Kestrel.oloproj"));
                const auto content = GameModuleHost::GetActiveContent();
                EXPECT_TRUE(content && content->Database) << (content ? content->Reason.ToStdString() : "no content");
                scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                scene->PinGameContent();
            }

            ~SyntheticContent()
            {
                Project::RestoreActive(m_Active, m_Assets);
            }

            SyntheticContent(const SyntheticContent&) = delete;
            SyntheticContent& operator=(const SyntheticContent&) = delete;

          private:
            Ref<Project> m_Active = Project::GetActive();
            Ref<AssetManagerBase> m_Assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            std::filesystem::path m_Directory;
        };

        // A lift line along x = `x` from z = 40 for `length` metres, and a trail
        // corridor beside it.
        C::PlacementCommand LiftLine(const Scene& scene, f32 x, f32 length = 100.0f)
        {
            return Shaped(scene, C::Kind::Lift, "kestrel.lift.test_line", { { x, 40.0f }, { x, 40.0f + length } }, 2.0f);
        }

        C::PlacementCommand TrailLine(const Scene& scene, f32 x, f32 length = 100.0f, C::SiteUse uses = {})
        {
            return Shaped(scene, C::Kind::Trail, "kestrel.work.trail", { { x, 40.0f }, { x, 40.0f + length } }, 3.0f, 0.0f, uses);
        }

        // The ground's height at a point, NaN off the parcel.
        f32 Height(const Scene& scene, glm::vec2 point)
        {
            return C::GroundHeight(scene, point).value_or(std::numeric_limits<f32>::quiet_NaN());
        }

        std::optional<u32> HistoryColumn(Scene& scene, std::string_view column)
        {
            const auto values = scene.GetGameState().Views.GetColumn<u32>(C::kHistoryView, column);
            return values.size() == 1 ? std::optional(values[0]) : std::nullopt;
        }

        // Places, tests and opens a record, from the next simulated second.
        void BuildAndOpen(Scene& scene, const C::PlacementCommand& command)
        {
            const i32 before = C::Find(scene)->Records.Num();
            Apply(scene, C::kPlace, command);
            if (C::Find(scene)->Records.Num() == before)
            {
                ADD_FAILURE() << "the placement did not add a record";
                return;
            }
            const u64 id = C::Find(scene)->Records.Last().Id;
            if (static_cast<C::Kind>(command.Kind) == C::Kind::Lift)
            {
                Apply(scene, C::kTest, C::ObjectCommand{ id });
                AdvanceTo(scene, Clock::Now(scene) + C::Find(scene)->TestDurationSeconds);
            }
            Apply(scene, C::kOpen, C::ObjectCommand{ id });
        }
    } // namespace

    using KestrelConstruction = KestrelSceneTest;

    // ── Footprint geometry ─────────────────────────────────────────────────────

    TEST(KestrelConstructionShape, NormalizeOrdersConvexPolygonsAndRefusesBadShapes)
    {
        auto clockwise = Polygon({ { 0, 0 }, { 0, 2 }, { 2, 2 }, { 2, 0 } });
        EXPECT_TRUE(Shape::Normalize(clockwise).empty());
        EXPECT_TRUE(Math::BitwiseEqual(clockwise.Points[0], glm::vec2(2, 0))) << "a clockwise polygon is reversed";
        auto bowTie = Polygon({ { 0, 0 }, { 2, 2 }, { 2, 0 }, { 0, 2 } });
        EXPECT_FALSE(Shape::Normalize(bowTie).empty());
        auto dented = Polygon({ { 0, 0 }, { 4, 0 }, { 2, 1 }, { 4, 4 }, { 0, 4 } });
        EXPECT_NE(Shape::Normalize(dented).find("convex"), std::string_view::npos);
        auto collinear = Polygon({ { 0, 0 }, { 1, 0 }, { 2, 0 } });
        EXPECT_FALSE(Shape::Normalize(collinear).empty());
        auto repeated = Corridor({ { 0, 0 }, { 0, 0 } }, 1.0f);
        EXPECT_NE(Shape::Normalize(repeated).find("distinct"), std::string_view::npos);
        auto wide = Corridor({ { 0, 0 }, { 0, 10 } }, Shape::kMaxHalfWidth * 2.0f);
        EXPECT_NE(Shape::Normalize(wide).find("width"), std::string_view::npos);
        auto line = Corridor({ { 0, 0 }, { 0, 10 }, { 5, 20 } }, 2.0f);
        EXPECT_TRUE(Shape::Normalize(line).empty());
        EXPECT_NEAR(Shape::Length(line), 10.0 + std::sqrt(125.0), 1e-9);
    }

    TEST(KestrelConstructionShape, OverlapIsExactForPolygonsAndCorridorsAndTouchingIsNotOverlap)
    {
        const auto a = Shape::Rectangle({ 1, 0.5f }, { 2, 1 }); // [0,2] x [0,1]
        EXPECT_TRUE(Shape::Overlaps(a, Shape::Rectangle({ 2, 0.5f }, { 2, 1 }))) << "half-shifted boxes sharing two edge lines overlap";
        EXPECT_TRUE(Shape::Overlaps(a, a)) << "a footprint overlaps itself";
        EXPECT_FALSE(Shape::Overlaps(a, Shape::Rectangle({ 3, 0.5f }, { 2, 1 }))) << "touching edges do not overlap";
        // A diamond whose bounding box meets the square's but whose area does not:
        // the old axis-aligned test called this an overlap.
        auto diamond = Polygon({ { 3, 1.5f }, { 4, 2.5f }, { 3, 3.5f }, { 2, 2.5f } });
        ASSERT_TRUE(Shape::Normalize(diamond).empty());
        EXPECT_FALSE(Shape::Overlaps(Shape::Rectangle({ 1, 1 }, { 2, 2 }), diamond));
        EXPECT_TRUE(Shape::Overlaps(Shape::Rectangle({ 2, 2 }, { 2, 2 }), diamond));

        const auto corridor = Corridor({ { -5, 3 }, { 5, 3 } }, 1.0f);
        EXPECT_FALSE(Shape::Overlaps(corridor, a)) << "2 m from the box, beyond the 1 m half width";
        EXPECT_TRUE(Shape::Overlaps(Corridor({ { -5, 1.5f }, { 5, 1.5f } }, 1.0f), a));
        EXPECT_TRUE(Shape::Overlaps(Corridor({ { 1, -5 }, { 1, 5 } }, 0.1f), a)) << "a corridor straight through";
        EXPECT_TRUE(Shape::Overlaps(Corridor({ { 0.5f, 0.5f }, { 1.5f, 0.5f } }, 0.1f), a)) << "a corridor wholly inside";
        EXPECT_TRUE(Shape::Overlaps(corridor, Corridor({ { 0, 0 }, { 0, 10 } }, 0.5f))) << "crossing corridors";
        EXPECT_FALSE(Shape::Overlaps(Corridor({ { 0, 0 }, { 0, 10 } }, 1.0f), Corridor({ { 2, 0 }, { 2, 10 } }, 1.0f)))
            << "parallel corridors whose edges touch";
        EXPECT_TRUE(Shape::Contains(corridor, { 0, 3.9f }));
        EXPECT_FALSE(Shape::Contains(corridor, { 0, 4.0f }));
        EXPECT_FALSE(Shape::Contains(a, { 0, 0.5f })) << "a polygon's edge is outside it";
    }

    // ── Asset ids from the ledger ─────────────────────────────────────────────

    TEST(KestrelConstructionLedger, AssetIdsComeFromTheLedgerAndNeverCollideWithExplicitOnes)
    {
        KestrelLedgerComponent ledger;
        ASSERT_EQ(Ledger::OpenBook(ledger, C::kBook, kFirstMonth, 1'000'000), Ledger::PostingError::None);
        EXPECT_EQ(Ledger::Capitalize(ledger, C::kBook, kFirstMonth, 0, 1), Ledger::PostingError::InvalidAsset);
        EXPECT_EQ(Ledger::Capitalize(ledger, C::kBook, kFirstMonth, std::numeric_limits<u64>::max(), 1), Ledger::PostingError::InvalidAsset);
        ASSERT_EQ(Ledger::Capitalize(ledger, C::kBook, kFirstMonth, 40, 1), Ledger::PostingError::None);
        EXPECT_EQ(Ledger::AllocateAssetId(ledger), 41u) << "allocation continues above every registered id";
        EXPECT_EQ(Ledger::AllocateAssetId(ledger), 42u);
        ledger.NextAssetId = 7;
        EXPECT_NE(Ledger::CheckInvariants(ledger), "") << "an asset at or above the next id is an inconsistent ledger";
        ledger.NextAssetId = std::numeric_limits<u64>::max();
        EXPECT_FALSE(Ledger::AllocateAssetId(ledger)) << "an exhausted id space allocates nothing";
    }

    // ── Every kind through the same lifecycle ─────────────────────────────────

    TEST_F(KestrelConstruction, ALiftKindRecordIsBuiltTestedOpenedRefundedAndDemolishedLikeABuilding)
    {
        SyntheticContent content(m_Scene);
        auto& site = SetupConstructionSite(*m_Scene);
        ASSERT_EQ(Cash(*m_Scene), 1'000'000);
        const auto lift = LiftLine(*m_Scene, 40.0f);
        EXPECT_EQ(lift.QuotedCost, 237'600) << "BaseCost 928, 100 m at 10, 72 m2 at stations and 376 m2 along the line, in minor units";
        Apply(*m_Scene, C::kPlace, lift);
        ASSERT_EQ(site.Records.Num(), 1);
        const C::Record& record = site.Records[0];
        EXPECT_EQ(record.Kind, C::Kind::Lift);
        EXPECT_NE(record.Asset, 0u);
        EXPECT_EQ(record.Asset + 1, Ledger::Find(*m_Scene)->NextAssetId) << "the asset id came from the ledger";
        EXPECT_EQ(Cash(*m_Scene), 762'400);
        const auto red = C::QueryAvailability(*m_Scene, 1);
        ASSERT_TRUE(red);
        EXPECT_EQ(red->Kind, C::Kind::Lift);
        EXPECT_EQ(red->Status, C::Lifecycle::Red);

        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 761'400);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Yellow);
        ExpectRefusal(*m_Scene, C::kOpen, 1, "This lift has not finished its test");
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), 999'000) << "the full refund; the test expense stays posted (D-7)";
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), 761'400);
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->AcceptsOrdinaryGuests());
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "This lift has been open");
        ExpectRefusal(*m_Scene, C::kUndo, 0, "Nothing can be undone");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 1 });
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open"); // closing never restores the refund

        // A paid replacement keeps the kind: a longer line, at the recovery rate.
        site.RecoveryBasisPoints = 5'000;
        auto longer = LiftLine(*m_Scene, 40.0f, 150.0f);
        longer.Object = 1;
        longer.QuotedCost = C::QuotePlacement(*m_Scene, longer).Cost;
        EXPECT_EQ(longer.QuotedCost, 307'600);
        auto wrongKind = TrailLine(*m_Scene, 40.0f);
        wrongKind.Object = 1;
        const auto refused = Submit(*m_Scene, C::kModify, wrongKind);
        EXPECT_FALSE(refused.Accepted);
        EXPECT_NE(refused.Reason.find("can take its place"), std::string::npos) << refused.Reason;
        Apply(*m_Scene, C::kModify, longer);
        EXPECT_EQ(Cash(*m_Scene), 760'400 + 118'800 - 307'600) << "half the original 237,600 recovered, the new line paid";
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 571'600 + 153'800 - 2'500);
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, ATrailKindRecordRefundsAtTheSiteRateAndBindsAPisteCorridor)
    {
        using namespace PisteNetwork;
        SyntheticContent content(m_Scene);
        auto& site = SetupConstructionSite(*m_Scene);
        site.RefundBasisPoints = 5'000;
        const auto trail = TrailLine(*m_Scene, 60.0f);
        EXPECT_EQ(trail.QuotedCost, 30'000) << "BaseCost 100 and 100 m at 2";
        Apply(*m_Scene, C::kPlace, trail);
        EXPECT_EQ(Cash(*m_Scene), 970'000);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), 985'000) << "half of the 30,000 actually paid";
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), 955'000);
        const u64 trailId = site.Records.Last().Id;

        // The corridor follows the trail's lifecycle through QueryAvailability.
        Apply(*m_Scene, kEditNode, Node{ 1, { 6'000, 4'000 }, NodeKind::Junction });
        Apply(*m_Scene, kEditNode, Node{ 2, { 6'000, 14'000 }, NodeKind::Junction });
        CorridorEdit corridor;
        corridor.Edge = Link{ 10, 1, 2, 60, 50, trailId };
        corridor.SampleCount = 2;
        corridor.Samples[0] = { { 6'000, 4'000 }, 0, 600 };
        corridor.Samples[1] = { { 6'000, 14'000 }, 0, 600 };
        Apply(*m_Scene, kEditCorridor, corridor);
        const auto* network = PisteNetwork::Find(*m_Scene);
        ASSERT_NE(network, nullptr);
        EXPECT_EQ(MakeAvailabilitySnapshot(*m_Scene, *network)(ElementKind::Segment, 10).State, Availability::Closed) << "red";
        ExpectRefusal(*m_Scene, C::kTest, trailId, "needs no test");
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ trailId });
        EXPECT_EQ(MakeAvailabilitySnapshot(*m_Scene, *network)(ElementKind::Segment, 10).State, Availability::Open) << "green";
        ExpectRefusal(*m_Scene, C::kUndo, trailId, "This piste has been open");

        // A corridor binds only a trail-kind record, a lift segment only a lift-kind one.
        BuildAndOpen(*m_Scene, LiftLine(*m_Scene, 100.0f));
        const u64 liftId = site.Records.Last().Id;
        corridor.Edge.ConstructionObject = liftId;
        auto refusal = Submit(*m_Scene, kEditCorridor, corridor);
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("trail-kind"), std::string::npos) << refusal.Reason;
        Apply(*m_Scene, kEditNode, Node{ 3, { 10'000, 4'000 }, NodeKind::LiftStation });
        Apply(*m_Scene, kEditNode, Node{ 4, { 10'000, 14'000 }, NodeKind::LiftStation });
        refusal = Submit(*m_Scene, kEditLift, Link{ 11, 3, 4, 60, 50, trailId });
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("lift-kind"), std::string::npos) << refusal.Reason;
        refusal = Submit(*m_Scene, kEditLift, Link{ 11, 3, 4, 60, 50, 999 });
        EXPECT_FALSE(refusal.Accepted);
        EXPECT_NE(refusal.Reason.find("not on the site"), std::string::npos) << refusal.Reason;
        Apply(*m_Scene, kEditLift, Link{ 11, 3, 4, 60, 50, liftId });
        EXPECT_EQ(MakeAvailabilitySnapshot(*m_Scene, *network)(ElementKind::Segment, 11).State, Availability::Open);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, BuildingOpensDirectlyAndRefusesTest)
    {
        SetupConstructionSite(*m_Scene);
        ASSERT_EQ(Cash(*m_Scene), 1'000'000);
        Apply(*m_Scene, C::kPlace, Request());
        ASSERT_TRUE(C::QueryAvailability(*m_Scene, 1));
        ExpectRefusal(*m_Scene, C::kTest, 1, "needs no test");
        EXPECT_EQ(Cash(*m_Scene), 975'000) << "no test cost is charged for a building";
        const auto open = C::QueryAvailability(*m_Scene, 1);
        ASSERT_TRUE(open);
        EXPECT_EQ(open->Status, C::Lifecycle::Green);
        EXPECT_TRUE(open->EverOpened);
        EXPECT_TRUE(open->AcceptsOrdinaryGuests());
        EXPECT_EQ(Cash(*m_Scene), 975'000) << "opening a building charges no test cost";
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 }); // and Open changes nothing

        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 1 });
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open");
        ExpectRefusal(*m_Scene, C::kTest, 1, "needs no test");
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Green);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    // The owner's playtest of 31 December 2026: nobody has to press Open after a test, and what a save holds stays as it is.
    TEST_F(KestrelConstruction, ALiftOpensWhenItsTestEndsAndASaveKeepsWhatIsClosed)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        const auto place = [&](f32 x)
        { Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { x, 40 }, { x, 120 } }, kLiftCorridor)); };
        const auto status = [](const Scene& scene, u64 id)
        { return C::QueryAvailability(scene, id)->Status; };
        ASSERT_NO_FATAL_FAILURE(place(60));
        AdvanceTo(*m_Scene, 600);
        EXPECT_EQ(status(*m_Scene, 1), C::Lifecycle::Red) << "it still needs its test";
        Apply(*m_Scene, C::kTest, C::ObjectCommand{ 1 });
        EXPECT_EQ(status(*m_Scene, 1), C::Lifecycle::Yellow);
        AdvanceTo(*m_Scene, 600 + site.TestDurationSeconds);
        EXPECT_EQ(status(*m_Scene, 1), C::Lifecycle::Green);
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1)->EverOpened);
        EXPECT_NE(Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, site.Records[0].Asset)->FirstDepreciationMonth, Ledger::kNoMonth);

        Apply(*m_Scene, C::kPlace, Request(100));
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 2 });
        // A lift whose test ended before lifts opened by themselves, as an older save holds it.
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 1 });
        auto& records = m_Scene->TryGetEntityWithUUID(UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().Records;
        records[0].Status = C::Lifecycle::Yellow;
        records[0].TestReadyAt = Clock::Now(*m_Scene) - 60;
        const auto bytes = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, bytes));
        AdvanceTo(*loaded, 7'200);
        EXPECT_EQ(status(*loaded, 2), C::Lifecycle::Red) << "closed stays closed";
        EXPECT_EQ(status(*loaded, 1), C::Lifecycle::Yellow) << "it waits for Open as before";
        Apply(*loaded, C::kOpen, C::ObjectCommand{ 1 });
        EXPECT_EQ(status(*loaded, 1), C::Lifecycle::Green);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*loaded)), "");
    }

    TEST_F(KestrelConstruction, AHutIsExtendedOnItsSpotAndThatCanBeUndoneForAShortWhile)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        const auto inService = [&](u64 asset)
        { return Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, asset)->FirstDepreciationMonth != Ledger::kNoMonth; };
        Apply(*m_Scene, C::kPlace, Request(30));
        Apply(*m_Scene, C::kPlace, Request(100, "kestrel.building.ticket_office"));
        ExpectRefusal(*m_Scene, C::kExtend, 2, "cannot be extended");
        AdvanceTo(*m_Scene, 7'200);
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 0u);
        const i64 cash = Cash(*m_Scene);
        const auto built = site.Records[0];

        Apply(*m_Scene, C::kExtend, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), cash - 25'000);
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Green) << "it stays open";
        EXPECT_EQ(site.Records[0].Asset, built.Asset) << "and its books go on";
        EXPECT_EQ(site.Records[0].Center, built.Center);
        ExpectRefusal(*m_Scene, C::kExtend, 1, "extended already");
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 1u);

        // The default undo takes the extension, the newest step, and leaves the hut.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_EQ(Cash(*m_Scene), cash);
        EXPECT_FALSE(site.Records[0].Extended);
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 0u);

        Apply(*m_Scene, C::kExtend, C::ObjectCommand{ 1 });
        const auto digest = StateDigest::Compute(*m_Scene);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        EXPECT_EQ(StateDigest::Compute(*loaded), digest);
        EXPECT_TRUE(C::Find(*loaded)->Records[0].Extended);

        AdvanceTo(*m_Scene, 7'200 + C::kUndoSeconds);
        EXPECT_TRUE(inService(site.Records[0].ExtensionAsset)) << "it wears from now on";
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 0u);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open");
        Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ 1 });
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, ABuildingCanBeUndoneForAShortWhileThoughItIsOpen)
    {
        const auto& site = SetupConstructionSite(*m_Scene);
        const auto inService = [&](i32 row)
        { return Ledger::FindAsset(*Ledger::Find(*m_Scene), C::kBook, site.Records[row].Asset)->FirstDepreciationMonth != Ledger::kNoMonth; };
        Apply(*m_Scene, C::kPlace, Request(30));
        AdvanceTo(*m_Scene, C::kUndoSeconds - 60);
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 1u);
        EXPECT_FALSE(inService(0));
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000) << "all of it back";
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));

        const u64 again = Clock::Now(*m_Scene);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 1 });
        EXPECT_EQ(C::QueryAvailability(*m_Scene, 1)->Status, C::Lifecycle::Green);
        AdvanceTo(*m_Scene, again + C::kUndoSeconds);
        EXPECT_TRUE(inService(0));
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 0u);
        ExpectRefusal(*m_Scene, C::kUndo, 1, "has been open");
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    // To open what is open changes nothing: it can still be undone for all its money, and only for as long as before.
    TEST_F(KestrelConstruction, OpeningAnOpenBuildingAgainKeepsTheTimeToUndoIt)
    {
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(30));
        AdvanceTo(*m_Scene, 60);
        Apply(*m_Scene, C::kOpen, C::ObjectCommand{ 1 });
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 1u);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_EQ(Cash(*m_Scene), 1'000'000) << "all of it back";
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelConstruction, EveryKindStatesWhyItIsRefused)
    {
        SyntheticContent content(m_Scene);
        SetupConstructionSite(*m_Scene);
        const auto refusal = [&](const C::PlacementCommand& command, std::string_view reason)
        {
            const auto receipt = Submit(*m_Scene, C::kPlace, command);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
        };
        Apply(*m_Scene, C::kPlace, Request(30.0f));
        Apply(*m_Scene, C::kPlace, LiftLine(*m_Scene, 80.0f));
        refusal(Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.test_line", { { 30, 20 }, { 30, 100 } }, 2.0f), "building already stands here");
        refusal(Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.test_line", { { 60, 60 }, { 100, 60 } }, 2.0f), "riders of both stand on the snow");
        refusal(Shaped(*m_Scene, C::Kind::Trail, "kestrel.work.trail", { { 30, 20 }, { 30, 100 } }, 3.0f), "building already stands here");
        // A trail passes under a lift.
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Trail, "kestrel.work.trail", { { 60, 60 }, { 100, 60 } }, 3.0f));
        refusal(Shaped(*m_Scene, C::Kind::Lift, "kestrel.lift.test_line", { { 120, 40 } }, 2.0f), "at least two points");
        refusal(Shaped(*m_Scene, C::Kind::Trail, "kestrel.lift.test_line", { { 120, 40 }, { 120, 80 } }, 2.0f), "piste cannot be built");
        refusal(Shaped(*m_Scene, C::Kind::Clear, "kestrel.work.clear", { { 120, 40 }, { 130, 50 }, { 120, 60 }, { 125, 50 } }), "convex");
        refusal(Shaped(*m_Scene, C::Kind::Grade, "kestrel.work.grade", { { 300, 40 }, { 320, 40 }, { 310, 60 } }), "over the edge");
        auto stale = LiftLine(*m_Scene, 200.0f);
        stale.QuotedCost += 1;
        refusal(stale, "price has just changed");
        auto payload = LiftLine(*m_Scene, 200.0f);
        payload.Points[5] = { 1.0f, 1.0f };
        refusal(payload, "payload are invalid");
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 200, 200, 10)); // 4
        refusal(Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 205, 205, 10), "must name that clearing");
        refusal(Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 205, 205, 10, 0.0f, { 0, 0, 4 }), "forest here is already cleared");
    }

    // ── Terrain and forest deltas, transactionally ────────────────────────────

    TEST_F(KestrelConstruction, GradingAndClearingChangeTheGroundAndForestOnlyWhenTheirTransactionCommits)
    {
        SyntheticContent content(m_Scene);
        SetupConstructionSite(*m_Scene);
        const glm::vec2 graded{ 100, 100 };
        const glm::vec2 cleared{ 60, 180 };
        ASSERT_FLOAT_EQ(Height(*m_Scene, graded), 0.0f);
        ASSERT_FALSE(C::IsForestCleared(*m_Scene, cleared));
        const auto grade = Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", graded.x, graded.y, 10, 2.0f);
        const auto clear = Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", cleared.x, cleared.y, 10);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto postings = Ledger::Find(*m_Scene)->PostingCount;
        for (const auto stage : { C::FailureAt::Terrain, C::FailureAt::Forest, C::FailureAt::Money })
        {
            SCOPED_TRACE(static_cast<int>(stage));
            for (const auto* command : { &grade, &clear })
            {
                const auto verdict = C::Place(*m_Scene, *command, stage);
                EXPECT_NE(verdict.Reason.find("injected"), std::string::npos) << verdict.Reason;
                EXPECT_FLOAT_EQ(Height(*m_Scene, graded), 0.0f) << "the terrain delta was rolled back";
                EXPECT_FALSE(C::IsForestCleared(*m_Scene, cleared)) << "the forest delta was rolled back";
                EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
                EXPECT_EQ(Ledger::Find(*m_Scene)->PostingCount, postings);
                EXPECT_EQ(Cash(*m_Scene), 1'000'000);
            }
        }

        Apply(*m_Scene, C::kPlace, grade);
        Apply(*m_Scene, C::kPlace, clear);
        EXPECT_FLOAT_EQ(Height(*m_Scene, graded), 2.0f);
        EXPECT_FLOAT_EQ(Height(*m_Scene, { 140, 100 }), 0.0f) << "outside the grading";
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, cleared));
        EXPECT_FALSE(C::IsForestCleared(*m_Scene, { 90, 180 }));
        const auto& records = C::Find(*m_Scene)->Records;
        ASSERT_EQ(records.Num(), 2);
        // Priced by size: 2 m of fill under every inside sample, and every inside
        // sample's cell of forest.
        const f64 cell = (256.0 / 255.0) * (256.0 / 255.0);
        const f64 samples = static_cast<f64>(records[1].Forest.Samples.Num());
        EXPECT_GT(samples, 300.0);
        EXPECT_NEAR(static_cast<f64>(records[1].Paid), static_cast<f64>(Ledger::ToMinorUnits(50)) + static_cast<f64>(Ledger::ToMinorUnits(1)) * samples * cell,
                    static_cast<f64>(Ledger::ToMinorUnits(1)))
            << "BaseCost 50 and one per square metre of cleared cells";
        EXPECT_GT(records[0].Paid, Ledger::ToMinorUnits(200 + 4 * 600)) << "about 400 samples raised 2 m";

        // Undo and redo take the deltas with them, and quote them again.
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 1 });
        EXPECT_FLOAT_EQ(Height(*m_Scene, graded), 0.0f);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });
        EXPECT_FALSE(C::IsForestCleared(*m_Scene, cleared));
        EXPECT_EQ(Cash(*m_Scene), 1'000'000);
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_FLOAT_EQ(Height(*m_Scene, graded), 2.0f);
        EXPECT_TRUE(C::IsForestCleared(*m_Scene, cleared));
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    // The slope overlay reads the ground placement checks: a grading changes the
    // bands and the overlay's height fingerprint.
    TEST_F(KestrelConstruction, TheSlopeOverlayReadsGradedGround)
    {
        SyntheticContent content(m_Scene);
        const auto& site = SetupConstructionSite(*m_Scene);
        TArray<f32> flat;
        u32 cells = 0;
        std::string reason;
        ASSERT_TRUE(C::ReadParcelGradients(*m_Scene, site, flat, cells, reason)) << reason;
        const u64 before = C::ReadHeightFingerprint(*m_Scene, site);
        EXPECT_FLOAT_EQ(*std::max_element(flat.begin(), flat.end()), 0.0f);
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 100, 100, 10, 2.0f));
        TArray<f32> graded;
        ASSERT_TRUE(C::ReadParcelGradients(*m_Scene, site, graded, cells, reason)) << reason;
        EXPECT_GT(*std::max_element(graded.begin(), graded.end()), 100.0f) << "2 m over a 1 m cell at the grading's edge";
        EXPECT_NE(C::ReadHeightFingerprint(*m_Scene, site), before);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_EQ(C::ReadHeightFingerprint(*m_Scene, site), before) << "the undone grading leaves the ground as it was";
    }

    // Scene copies share the decoded ground (GroundCache): each still reads its
    // own records' grades, before and after either changes them.
    TEST_F(KestrelConstruction, SceneCopiesEachReadTheirOwnGradedGround)
    {
        SyntheticContent content(m_Scene);
        SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 100, 100, 10, 2.0f));
        Ref<Scene> copy = Scene::Copy(m_Scene);
        copy->SetRenderingEnabled(false);
        copy->PinGameContent();
        ASSERT_NE(C::Find(*copy), nullptr);
        ASSERT_EQ(C::Find(*copy)->Ground, C::Find(*m_Scene)->Ground) << "the cache is shared, which is what this test is about";
        EXPECT_FLOAT_EQ(Height(*copy, { 100, 100 }), 2.0f);
        Apply(*copy, C::kUndo, C::ObjectCommand{});
        EXPECT_FLOAT_EQ(Height(*copy, { 100, 100 }), 0.0f);
        EXPECT_FLOAT_EQ(Height(*m_Scene, { 100, 100 }), 2.0f) << "the original keeps its grading";
        Apply(*copy, C::kPlace, Square(*copy, C::Kind::Grade, "kestrel.work.grade", 100, 100, 10, 5.0f));
        EXPECT_FLOAT_EQ(Height(*copy, { 100, 100 }), 5.0f);
        EXPECT_FLOAT_EQ(Height(*m_Scene, { 100, 100 }), 2.0f);
    }

    // Review findings on the footprint and its ground (#1990).
    TEST_F(KestrelConstruction, FootprintsAreMeasuredInTheParcelsOwnFrame)
    {
        SyntheticContent content(m_Scene);
        auto& site = SetupConstructionSite(*m_Scene);

        // Far from the origin, f32 rounds a 0.1 m rectangle to a line: refused, not committed.
        const auto distant = Submit(*m_Scene, C::kPlace, C::BuildingAt(ContentRef::FromId("kestrel.building.post"), Ledger::ToMinorUnits(1), 16'777'248.0f, 30.0f));
        EXPECT_FALSE(distant.Accepted);
        EXPECT_NE(distant.Reason.find("has no area"), std::string::npos) << distant.Reason;

        // A forest clearing ending at x = 10.25 clears the sample near x = 10; a hut
        // from x = 10.6 does not stand in its nearest-sample region, so it need not
        // name the clearing.
        Apply(*m_Scene, C::kPlace, Shaped(*m_Scene, C::Kind::Clear, "kestrel.work.clear", { { 2, 20 }, { 10.25f, 20 }, { 10.25f, 40 }, { 2, 40 } })); // 1
        auto beside = Request(14.1f);
        const auto quote = C::QuotePlacement(*m_Scene, beside);
        EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        EXPECT_EQ(quote.Required.ForestSource, 0u);

        // A replacement whose new site lies on a newer clearing is refused by the
        // preview, which cannot propose a source the command could not name.
        BuildAndOpen(*m_Scene, Request(120.0f));                                                         // 2
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 200, 30, 10)); // 3
        auto moved = Request(200.0f);
        moved.Object = 2;
        const auto replacement = C::QuotePlacement(*m_Scene, moved);
        EXPECT_FALSE(replacement.Verdict.Accepted);
        EXPECT_NE(replacement.Verdict.Reason.find("has changed since this was built"), std::string::npos) << replacement.Verdict.Reason;

        // On a parcel turned 45 degrees, a 1 m corridor whose centre line runs 1.2 m
        // inside the edge stays on it; 0.9 m inside, it leaves.
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        auto rotated = Scene::Create();
        rotated->SetRenderingEnabled(false);
        rotated->PinGameContent();
        auto& turnedSite = CreateConstructionSite(*rotated);
        auto turned = rotated->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(turned);
        turned->GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::radians(45.0f), 0.0f });
        rotated->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_TRUE(turnedSite.TerrainFingerprint);
        const glm::mat4 model = turned->GetComponent<TransformComponent>().GetTransform();
        const auto world = [&](f32 x, f32 z)
        {
            const glm::vec4 p = model * glm::vec4(x, 0.0f, z, 1.0f);
            return glm::vec2(p.x, p.z);
        };
        const auto corridor = [&](f32 inside)
        {
            const glm::vec2 a = world(60.0f, inside);
            const glm::vec2 b = world(120.0f, inside);
            return C::QuotePlacement(*rotated, Shaped(*rotated, C::Kind::Trail, "kestrel.work.trail", { a, b }, 1.0f));
        };
        EXPECT_TRUE(corridor(1.2f).Verdict.Accepted) << corridor(1.2f).Verdict.Reason;
        const auto outside = corridor(0.9f);
        EXPECT_FALSE(outside.Verdict.Accepted);
        EXPECT_NE(outside.Verdict.Reason.find("over the edge"), std::string::npos) << outside.Verdict.Reason;
        (void)site;
    }

    // Far from the origin f32 collapses the parcel's cell quads to lines; a cell
    // under the footprint still counts as covered, so its slope is checked.
    TEST_F(KestrelConstruction, CellsFarFromTheOriginAreStillCheckedForSlope)
    {
        auto& site = CreateConstructionSite(*m_Scene);
        auto terrain = m_Scene->TryGetEntityWithUUID(UUID(kTerrainId));
        ASSERT_TRUE(terrain);
        // A 256-sample field, flat but for a steep plateau in its middle.
        const auto path = FreshTempDir("FarOriginTerrain") / "height.pgm";
        constexpr i32 resolution = 256;
        std::vector<char> heights(resolution * resolution, 0);
        for (i32 z = 118; z < 138; ++z)
        {
            for (i32 x = 118; x < 138; ++x)
                heights[static_cast<sizet>(z * resolution + x)] = static_cast<char>((x + z) % 2 == 0 ? 120 : 0);
        }
        {
            std::ofstream file(path, std::ios::binary);
            file << "P5\n256 256\n255\n";
            file.write(heights.data(), static_cast<std::streamsize>(heights.size()));
        }
        auto& surface = terrain->GetComponent<TerrainComponent>();
        surface.m_HeightmapPath = path.string();
        surface.m_WorldSizeX = 255.0f;
        surface.m_WorldSizeZ = 255.0f;
        auto& transform = terrain->GetComponent<TransformComponent>();
        transform.Translation = { 33'554'432.0f, 0.0f, 33'554'432.0f };
        transform.SetRotationEuler({ 0.0f, glm::radians(45.0f), 0.0f });
        transform.Scale = { 0.5f, 1.0f, 8.0f };
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_TRUE(site.TerrainFingerprint);
        const glm::vec4 centre = transform.GetTransform() * glm::vec4(128.0f, 0.0f, 128.0f, 1.0f);
        auto onPlateau = Request(centre.x);
        onPlateau.Points[0].y = centre.z;
        const auto refused = Submit(*m_Scene, C::kPlace, onPlateau);
        EXPECT_FALSE(refused.Accepted) << "a footprint on the jagged plateau";
        EXPECT_NE(refused.Reason.find("too steep"), std::string::npos) << refused.Reason;
    }

    TEST_F(KestrelConstruction, WhatStandsOnGradedOrClearedGroundNamesItAndUndoWaitsForIt)
    {
        SyntheticContent content(m_Scene);
        auto& site = SetupConstructionSite(*m_Scene);
        Apply(*m_Scene, C::kPlace, Request(160.0f));                                                           // 1: a hut beside the grading
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 100, 30, 12, 3.0f)); // 2

        // The quote names the grading; a placement that leaves it out, or names
        // something else, is refused with the reason.
        auto hut = Request(100.0f);
        const auto quote = C::QuotePlacement(*m_Scene, hut);
        EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        EXPECT_EQ(quote.Required.TerrainSource, 2u);
        EXPECT_FLOAT_EQ(quote.CenterY, 5.0f) << "3 m of grading under a 4 m hut";
        auto refused = Submit(*m_Scene, C::kPlace, hut);
        EXPECT_FALSE(refused.Accepted);
        EXPECT_NE(refused.Reason.find("must name that grading"), std::string::npos) << refused.Reason;
        hut.Uses.TerrainSource = 1;
        refused = Submit(*m_Scene, C::kPlace, hut);
        EXPECT_NE(refused.Reason.find("name a present grading"), std::string::npos) << refused.Reason;
        hut.Uses = quote.Required;
        Apply(*m_Scene, C::kPlace, hut); // 3
        EXPECT_FLOAT_EQ(site.Records.Last().Center.y, 5.0f);

        // A second grading may not move the ground under the huts it does not rely on.
        refused = Submit(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 160, 30, 6, 1.0f));
        EXPECT_NE(refused.Reason.find("There is a building on this ground"), std::string::npos) << refused.Reason;
        refused = Submit(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 110, 30, 6, 1.0f));
        EXPECT_FALSE(refused.Accepted) << "graded ground cannot be graded again";

        // Undo is dependency-safe: the grading waits for the hut on it, and the
        // default undo passes over it to the newest step that can be undone.
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undo"), 3u);
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 2u) << "the grading is relied on";
        ExpectRefusal(*m_Scene, C::kUndo, 2, "built on this levelled ground");
        BuildAndOpen(*m_Scene, Request(220.0f));
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ 4 }); // 4, used and closed: no longer undoable
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 2u);
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 3)) << "the newest undoable step is the hut on the grading, not the opened hut";
        EXPECT_TRUE(C::QueryAvailability(*m_Scene, 4));
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 2u) << "the grading is free now";
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 2));
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{});
        EXPECT_FALSE(C::QueryAvailability(*m_Scene, 1));
        ExpectRefusal(*m_Scene, C::kUndo, 0, "Nothing can be undone");
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undoable"), 0u);
        EXPECT_EQ(HistoryColumn(*m_Scene, "Undo"), 1u);

        // Redo replays in order and re-checks what each step relies on.
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
        EXPECT_FLOAT_EQ(site.Records[2].Center.y, 5.0f);
        EXPECT_EQ(site.Records[2].Uses.TerrainSource, 2u);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    // G-17: every kind, its deltas and its lifecycle reach the same state at
    // speed 1, speed 5 and advance-to, wherever the camera is.
    TEST_F(KestrelConstruction, EveryKindAgreesAtSpeedOneFiveAndAdvanceTo)
    {
        std::string reference;
        for (const u32 speed : { 1u, 5u, 0u })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            SetupConstructionSite(*scene);
            ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), C::kBook, kFirstMonth, 200'000), Ledger::PostingError::None);
            auto camera = scene->CreateEntity("Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            camera.GetComponent<TransformComponent>().Translation.z = static_cast<f32>(speed) * 70.0f;
            Apply(*scene, C::kPlace, Square(*scene, C::Kind::Grade, "kestrel.work.grade", 60, 60, 10, 1.5f));                                // 1
            Apply(*scene, C::kPlace, Square(*scene, C::Kind::Clear, "kestrel.work.clear", 160, 60, 10));                                     // 2
            Apply(*scene, C::kPlace, Shaped(*scene, C::Kind::Trail, "kestrel.work.trail", { { 200, 120 }, { 200, 220 } }, 3.0f));            // 3
            Apply(*scene, C::kPlace, Shaped(*scene, C::Kind::Lift, "kestrel.lift.rope_tow", { { 120, 120 }, { 120, 220 } }, kLiftCorridor)); // 4
            auto hut = Request(60.0f);
            hut.Points[0].y = 60.0f;
            hut.Uses = C::QuotePlacement(*scene, hut).Required;
            Apply(*scene, C::kPlace, hut); // 5
            Apply(*scene, C::kTest, C::ObjectCommand{ 4 });
            if (speed == 0)
                AdvanceTo(*scene, 60);
            else
            {
                Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                scene->OnUpdateRuntime(Timestep{ speed == 1 ? 1.0f : 0.25f });
            }
            ASSERT_EQ(Clock::Now(*scene), 60u);
            for (u64 id = 1; id <= 5; ++id)
                Apply(*scene, C::kOpen, C::ObjectCommand{ id });
            EXPECT_FLOAT_EQ(Height(*scene, { 60, 60 }), 1.5f);
            EXPECT_TRUE(C::IsForestCleared(*scene, { 160, 60 }));
            const std::string digest = StateDigest::Compute(*scene).ToString();
            if (reference.empty())
                reference = digest;
            EXPECT_EQ(digest, reference) << "Mode " << speed;
        }
    }

    TEST_F(KestrelConstruction, EveryKindSavesRestoresAndDigestsItsFootprintAndDeltas)
    {
        SyntheticContent content(m_Scene);
        SetupConstructionSite(*m_Scene);
        BuildAndOpen(*m_Scene, LiftLine(*m_Scene, 40.0f));                                                      // 1
        Apply(*m_Scene, C::kPlace, TrailLine(*m_Scene, 60.0f));                                                 // 2
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Grade, "kestrel.work.grade", 150, 150, 10, 1.5f)); // 3
        Apply(*m_Scene, C::kPlace, Square(*m_Scene, C::Kind::Clear, "kestrel.work.clear", 200, 60, 10));        // 4
        auto hut = Request(150.0f);
        hut.Points[0].y = 150.0f;
        hut.Uses = C::QuotePlacement(*m_Scene, hut).Required;
        Apply(*m_Scene, C::kPlace, hut); // 5
        Apply(*m_Scene, C::kUndo, C::ObjectCommand{ 2 });

        const auto digest = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), digest);
        EXPECT_EQ(Ledger::Find(*restored)->NextAssetId, Ledger::Find(*m_Scene)->NextAssetId) << "the allocator is saved";
        EXPECT_FLOAT_EQ(Height(*restored, { 150, 150 }), 1.5f);
        EXPECT_TRUE(C::IsForestCleared(*restored, { 200, 60 }));
        EXPECT_EQ(C::QueryAvailability(*restored, 1)->Kind, C::Kind::Lift);
        EXPECT_TRUE(C::QueryAvailability(*restored, 1)->EverOpened);
        ASSERT_GE(C::Find(*restored)->Records.Num(), 2);
        EXPECT_EQ(C::Find(*restored)->Records[1].Kind, C::Kind::Trail) << "an undone trail waits on the redo stack";
        EXPECT_FALSE(C::Find(*restored)->Records[1].Present);

        // Both worlds continue alike: the hut, then the grading, undone; the trail redone.
        for (auto scene : { m_Scene, restored })
        {
            Apply(*scene, C::kUndo, C::ObjectCommand{ 5 });
            Apply(*scene, C::kUndo, C::ObjectCommand{ 3 });
            EXPECT_FLOAT_EQ(Height(*scene, { 150, 150 }), 0.0f);
        }
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));

        // Negative controls: one terrain offset and one cleared sample move the digest.
        auto& site = const_cast<KestrelConstructionComponent&>(*C::Find(*m_Scene));
        auto& clearing = site.Records[3];
        ASSERT_EQ(clearing.Kind, C::Kind::Clear);
        const auto settled = StateDigest::Compute(*m_Scene);
        const u32 sample = clearing.Forest.Samples[0];
        clearing.Forest.Samples[0] = sample - 1;
        EXPECT_NE(StateDigest::Compute(*m_Scene), settled) << "the forest delta is digested";
        clearing.Forest.Samples[0] = sample;
        // A command replaces the records it commits: take them again after it.
        Apply(*m_Scene, C::kRedo, C::ObjectCommand{ 3 });
        auto& grading = site.Records[2];
        auto& cleared = site.Records[3];
        ASSERT_EQ(grading.Kind, C::Kind::Grade);
        const auto graded = StateDigest::Compute(*m_Scene);
        grading.Terrain[0].Offsets[0] += 0.25f;
        EXPECT_NE(StateDigest::Compute(*m_Scene), graded) << "the terrain delta is digested";
        grading.Terrain[0].Offsets[0] -= 0.25f;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), graded);

        // A delta on a record that cannot carry one is a malformed save.
        cleared.Terrain = grading.Terrain;
        EXPECT_TRUE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty()) << "a clearing with a terrain delta is refused";
        cleared.Terrain.Reset();
        EXPECT_FALSE(SaveGameSerializer::CaptureSceneState(*m_Scene).empty());
    }
} // namespace Kestrel::Tests
