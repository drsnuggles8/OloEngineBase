// OLO_TEST_LAYER: Functional
//
// Demolishing just works (#22 of the playtest of 1 January 2027): what merely touches a lift or a piste does not
// hold it back. A piste stays when its lift goes, and is closed when no lift leads to it any more; a piste with
// people on it closes and goes when they are down; levelled ground a neighbour stands on stays.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelTrailTool.h"

#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace N = PisteNetwork;
    using KestrelTakingAway = KestrelSceneTest;

    namespace
    {
        constexpr std::string_view kTow = "kestrel.lift.rope_tow";

        KestrelConstructionComponent& StartResort(Scene& scene)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            terrain.AddComponent<TerrainComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 5'000'000;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.State.Now = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            return site;
        }

        LiftTool::Built BuildTow(Scene& scene, glm::vec2 bottom, glm::vec2 top)
        {
            const auto content = Content::ForScene(scene);
            const auto half = static_cast<f32>(content->Find(kTow)->GetNumber("CorridorHalfWidthMetres").value());
            const std::array line{ bottom, top };
            auto command = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(kTow), 0, line, half);
            const auto quote = C::QuotePlacement(scene, command);
            EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            Apply(scene, LiftTool::kBuildCommand, command);
            return LiftTool::FindBuilt(scene, C::Find(scene)->Records.Last().Id).value_or(LiftTool::Built{});
        }

        u64 BuildPiste(Scene& scene, std::string_view name, N::Id from, N::Id to, std::initializer_list<N::Point> points, u64 edit = 0)
        {
            N::TrailCommand trail;
            trail.Edit = edit;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
            trail.Count = static_cast<u32>(points.size());
            std::ranges::copy(points, trail.Points.begin());
            std::fill_n(trail.WidthsCm.begin(), trail.Count, 800u);
            trail.From = from;
            trail.To = to;
            std::ranges::copy(name, trail.Name.begin());
            const auto quote = C::GetTrailPreview(scene, trail);
            EXPECT_TRUE(quote.Verdict.Accepted) << name << ": " << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            Apply(scene, N::kBuildTrail, trail);
            return C::Find(scene)->Records.Last().Id;
        }

        const C::Record& RecordOf(const Scene& scene, u64 id)
        {
            const auto& records = C::Find(scene)->Records;
            const auto found = std::ranges::find(records, id, &C::Record::Id);
            EXPECT_TRUE(found != records.end()) << id;
            return *found;
        }

        bool Stands(const Scene& scene, u64 id)
        {
            return C::QueryAvailability(scene, id).has_value();
        }

        // Two tows side by side, a piste from the top of the one to the bottom of the other.
        struct Pair
        {
            LiftTool::Built West, East;
            u64 FromWest = 0;
        };

        Pair BuildPair(Scene& scene)
        {
            Pair pair;
            pair.West = BuildTow(scene, { 60, 40 }, { 60, 200 });
            pair.East = BuildTow(scene, { 180, 40 }, { 180, 200 });
            pair.FromWest = BuildPiste(scene, "Westwards", pair.West.Top, pair.East.Bottom, { { 6000, 20000 }, { 9000, 22000 }, { 12000, 16000 }, { 15000, 3000 }, { 18000, 4000 } });
            return pair;
        }

        void Open(Scene& scene, u64 lift, std::initializer_list<u64> pistes)
        {
            Apply(scene, C::kTest, C::ObjectCommand{ lift });
            for (const u64 piste : pistes)
            {
                if (RecordOf(scene, piste).Status != C::Lifecycle::Green)
                    Apply(scene, C::kOpen, C::ObjectCommand{ piste });
            }
            AdvanceTo(scene, RecordOf(scene, lift).TestReadyAt);
            Apply(scene, C::kOpen, C::ObjectCommand{ lift });
        }
    } // namespace

    TEST_F(KestrelTakingAway, ALiftGoesItsPisteStaysClosedAndANewLiftTakesItOver)
    {
        const auto& site = StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        ASSERT_TRUE(tow.Record);
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, tow.Record, { piste }));
        ASSERT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Green);

        const auto cash = Cash(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ tow.Record }));
        EXPECT_FALSE(Stands(*m_Scene, tow.Record));
        ASSERT_TRUE(Stands(*m_Scene, piste));
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Red) << "nobody gets up there any more";
        EXPECT_EQ(Cash(*m_Scene), cash - Ledger::ToMinorUnits(site.DemolitionCost));
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
        EXPECT_EQ(N::Find(*m_Scene)->GetPistes().size(), 1u);

        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved)) << "a piste without its lift can be saved";
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));

        // The ends the piste kept belong to the next lift that stands on them.
        const auto next = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        ASSERT_TRUE(next.Record);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(next.Top).Outgoing.size(), 1u);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(next.Bottom).Incoming.size(), 1u);
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, next.Record, { piste }));
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Green);
        // And a second time.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ next.Record }));
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Red);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ piste }));
        EXPECT_TRUE(N::Find(*m_Scene)->GetPistes().empty());
        EXPECT_TRUE(C::Find(*m_Scene)->Records.IsEmpty());
    }

    // A piste is older than the lift that took its ends over, and can be changed and built again all the same.
    TEST_F(KestrelTakingAway, APisteWhoseLiftWasReplacedCanStillBeEdited)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        ASSERT_TRUE(tow.Record);
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ tow.Record }));
        // While its ends are free.
        ASSERT_EQ(BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12500, 12000 }, { 10000, 3500 }, { 6000, 4000 } }, piste), piste);
        const auto next = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        ASSERT_TRUE(next.Record);
        ASSERT_EQ(next.Top, tow.Top) << "the new lift stands on the ends of the piste";

        // Undone and built again on the new lift.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ piste }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ piste }));

        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, next.Record, { piste }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ piste }));
        BuildPiste(*m_Scene, "Home", next.Top, next.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 13000, 12000 }, { 10000, 3500 }, { 6000, 4000 } }, piste);
        EXPECT_FLOAT_EQ(RecordOf(*m_Scene, piste).Shape.Points[2].x, 130.0f);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(next.Top).Outgoing.size(), 1u);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(next.Bottom).Incoming.size(), 1u);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ piste }));

        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));

        // And the new lift goes as the old one did.
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, next.Record, false).Closing, 1u);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ next.Record }));
        ASSERT_TRUE(Stands(*m_Scene, piste));
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Red);
    }

    // What was undone can be built again after a lift newer than the undone piste has gone: the piste too where its ends
    // stay, and if they go with that lift, the piste leaves the list and does not block what was undone before it.
    TEST_F(KestrelTakingAway, AnUndonePisteDoesNotBlockRedoWhenALiftNewerThanItGoes)
    {
        for (const bool replaced : { true, false })
        {
            SCOPED_TRACE(replaced ? "the lift took its ends over" : "it was led to the lift by an edit");
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartResort(*scene);
            const auto other = BuildTow(*scene, { 180, 40 }, { 180, 200 });
            LiftTool::Built first;
            if (replaced)
                first = BuildTow(*scene, { 60, 40 }, { 60, 200 });
            const std::initializer_list<N::Point> line{ { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } };
            const u64 piste = replaced ? BuildPiste(*scene, "Home", first.Top, first.Bottom, line)
                                       : BuildPiste(*scene, "Home", 0, 0, { { 9000, 19500 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 9000, 4500 } });
            if (replaced)
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kDemolish, C::ObjectCommand{ first.Record }));
            const auto next = BuildTow(*scene, { 60, 40 }, { 60, 200 });
            ASSERT_TRUE(next.Record);
            if (!replaced)
                BuildPiste(*scene, "Home", next.Top, next.Bottom, line, piste);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ other.Record }));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{ piste }));
            ASSERT_EQ(C::Find(*scene)->Redo.Num(), 2);

            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kDemolish, C::ObjectCommand{ next.Record }));
            const auto saved = SaveGameSerializer::CaptureSceneState(*scene);
            auto copy = Scene::Create();
            copy->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
            for (i32 left = C::Find(*scene)->Redo.Num(); left > 0; --left)
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kRedo, C::ObjectCommand{}));
            EXPECT_TRUE(Stands(*scene, other.Record));
            EXPECT_EQ(Stands(*scene, piste), replaced);
        }
    }

    // Two pistes undone, the one on the other: taking away a lift that has nothing to do with them keeps both for redo.
    TEST_F(KestrelTakingAway, AnUnrelatedLiftThatGoesKeepsUndonePistesForRedo)
    {
        StartResort(*m_Scene);
        const auto west = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const auto east = BuildTow(*m_Scene, { 180, 40 }, { 180, 200 });
        const u64 main = BuildPiste(*m_Scene, "Main", west.Top, 0, { { 6000, 20000 }, { 9000, 20500 }, { 12000, 12000 } });
        const u64 branch = BuildPiste(*m_Scene, "Branch", RecordOf(*m_Scene, main).Trail.FirstNode + 2, 0, { { 12000, 12000 }, { 12500, 8000 }, { 12000, 4000 } });
        for (const u64 piste : { branch, main })
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ piste }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ east.Record }));
        ASSERT_EQ(C::Find(*m_Scene)->Redo.Num(), 2);
        for (const u64 piste : { main, branch })
        {
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{}));
            EXPECT_TRUE(Stands(*m_Scene, piste));
        }
    }

    // The question before something goes: what closes with it is the same with people on the piste, and for the step
    // Ctrl+Z takes back.
    TEST_F(KestrelTakingAway, ThePlayerIsToldWhatClosesBeforeItGoes)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const u64 main = BuildPiste(*m_Scene, "Main", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        const N::Id fork = RecordOf(*m_Scene, main).Trail.FirstNode + 2;
        const u64 branch = BuildPiste(*m_Scene, "Branch", fork, 0, { { 12000, 12000 }, { 16000, 9000 }, { 18000, 4000 } });
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, 0, true).Record, branch) << "the newest step";
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, main, true).Closing, 0u) << "the branch is not open yet";
        for (const u64 piste : { main, branch })
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ piste }));
        // Not opened, so undo still gives its money back, and two open pistes hang on it.
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, tow.Record, true).Closing, 2u);
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, tow.Record, {}));
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, tow.Record, true).Closing, 0u) << "it is refused: it has been open";
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, tow.Record, false).Closing, 2u);

        auto preview = C::PreviewDeparture(*m_Scene, main, false);
        EXPECT_EQ(preview.Closing, 1u);
        EXPECT_FALSE(preview.Waits);
        const N::Id segment = RecordOf(*m_Scene, main).Trail.FirstSegment;
        Guests::Ensure(*m_Scene).Occupancy[segment] = 1;
        preview = C::PreviewDeparture(*m_Scene, main, false);
        EXPECT_EQ(preview.Closing, 1u) << "the branch closes later, and the player is asked now";
        EXPECT_TRUE(preview.Waits);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ main }));
        EXPECT_EQ(RecordOf(*m_Scene, branch).Status, C::Lifecycle::Green) << "until the last one is down";
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, 0, true).Record, main);
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, 0, true).Closing, 0u) << "undo keeps it";
        Guests::Ensure(*m_Scene).Occupancy.erase(segment);
        AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + 120);
        EXPECT_FALSE(Stands(*m_Scene, main));
        EXPECT_EQ(RecordOf(*m_Scene, branch).Status, C::Lifecycle::Red);
    }

    // Two ways to one piste: the first still waits for its last people when the second is asked about.
    TEST_F(KestrelTakingAway, AWayUpThatIsGoingAlreadyDoesNotHideWhatCloses)
    {
        StartResort(*m_Scene);
        const auto west = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const auto east = BuildTow(*m_Scene, { 180, 40 }, { 180, 200 });
        const u64 first = BuildPiste(*m_Scene, "First", west.Top, 0, { { 6000, 20000 }, { 9000, 20500 }, { 12000, 12000 } });
        const N::Id fork = RecordOf(*m_Scene, first).Trail.FirstNode + 2;
        const u64 second = BuildPiste(*m_Scene, "Second", east.Top, fork, { { 18000, 20000 }, { 15000, 20500 }, { 12000, 12000 } });
        const u64 below = BuildPiste(*m_Scene, "Below", fork, 0, { { 12000, 12000 }, { 12500, 8000 }, { 12000, 4000 } });
        for (const u64 piste : { first, second, below })
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ piste }));
        const N::Id segment = RecordOf(*m_Scene, first).Trail.FirstSegment;
        Guests::Ensure(*m_Scene).Occupancy[segment] = 1;
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, first, false).Closing, 0u) << "the second still leads there";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ first }));
        ASSERT_TRUE(RecordOf(*m_Scene, first).Leaving);
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, second, false).Closing, 1u);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ second }));
        EXPECT_FALSE(Stands(*m_Scene, second));
        EXPECT_EQ(RecordOf(*m_Scene, below).Status, C::Lifecycle::Green) << "while the first still stands";
        Guests::Ensure(*m_Scene).Occupancy.erase(segment);
        AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + 120);
        EXPECT_FALSE(Stands(*m_Scene, first));
        EXPECT_EQ(RecordOf(*m_Scene, below).Status, C::Lifecycle::Red);
    }

    // The lift goes while the piste from its top waits for its last people: what hangs on that piste closes at once.
    TEST_F(KestrelTakingAway, TheLiftOfAWaitingPisteNamesWhatClosesAtOnce)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const u64 main = BuildPiste(*m_Scene, "Main", tow.Top, 0, { { 6000, 20000 }, { 9000, 20500 }, { 12000, 12000 } });
        const u64 below = BuildPiste(*m_Scene, "Below", RecordOf(*m_Scene, main).Trail.FirstNode + 2, 0, { { 12000, 12000 }, { 12500, 8000 }, { 12000, 4000 } });
        for (const u64 piste : { main, below })
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ piste }));
        Guests::Ensure(*m_Scene).Occupancy[RecordOf(*m_Scene, main).Trail.FirstSegment] = 1;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ main }));
        ASSERT_TRUE(RecordOf(*m_Scene, main).Leaving);
        EXPECT_EQ(C::PreviewDeparture(*m_Scene, tow.Record, false).Closing, 1u);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ tow.Record }));
        EXPECT_EQ(RecordOf(*m_Scene, below).Status, C::Lifecycle::Red);
    }

    // Undo gives a waiting piste back as it was; Open opens it, also for the first time, and the world can be saved.
    TEST_F(KestrelTakingAway, AWaitingPisteThatWasNeverOpenOpensLikeAnyOther)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kSetTraffic, N::TrafficEdit{ RecordOf(*m_Scene, piste).Trail.FirstSegment, 1 }));
        for (const bool opens : { false, true })
        {
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ piste }));
            ASSERT_TRUE(RecordOf(*m_Scene, piste).Leaving);
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, opens ? C::kOpen : C::kUndo, C::ObjectCommand{ piste }));
            const auto& record = RecordOf(*m_Scene, piste);
            EXPECT_FALSE(record.Leaving);
            EXPECT_EQ(record.Status, opens ? C::Lifecycle::Green : C::Lifecycle::Red);
            EXPECT_EQ(record.EverOpened, opens);
            auto copy = Scene::Create();
            copy->SetRenderingEnabled(false);
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, SaveGameSerializer::CaptureSceneState(*m_Scene)));
        }
    }

    // Traffic the network itself counts holds a piste as its guests do: a save may not name it on a piste that is gone.
    TEST_F(KestrelTakingAway, APisteWaitsForTheNetworksOwnTraffic)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        const N::Id segment = RecordOf(*m_Scene, piste).Trail.FirstSegment;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kSetTraffic, N::TrafficEdit{ segment, 1 }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ piste }));
        ASSERT_TRUE(Stands(*m_Scene, piste));
        EXPECT_TRUE(RecordOf(*m_Scene, piste).Leaving);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, N::kSetTraffic, N::TrafficEdit{ segment, 0 }));
        AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + 120);
        EXPECT_FALSE(Stands(*m_Scene, piste));
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
    }

    TEST_F(KestrelTakingAway, OnlyAPisteWithoutAnyOtherWayUpIsClosed)
    {
        StartResort(*m_Scene);
        const auto pair = BuildPair(*m_Scene);
        const u64 round = BuildPiste(*m_Scene, "Round", pair.East.Top, pair.East.Bottom, { { 18000, 20000 }, { 21000, 20500 }, { 23000, 12000 }, { 21000, 3500 }, { 18000, 4000 } });
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, pair.East.Record, { round }));
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, pair.West.Record, { pair.FromWest }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ pair.West.Record }));
        EXPECT_EQ(RecordOf(*m_Scene, pair.FromWest).Status, C::Lifecycle::Red);
        EXPECT_EQ(RecordOf(*m_Scene, round).Status, C::Lifecycle::Green);
        EXPECT_EQ(RecordOf(*m_Scene, pair.East.Record).Status, C::Lifecycle::Green);
    }

    TEST_F(KestrelTakingAway, APisteWithPeopleOnItClosesAndGoesWhenTheyAreDown)
    {
        StartResort(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        ASSERT_NO_FATAL_FAILURE(Open(*m_Scene, tow.Record, { piste }));
        const N::Id segment = RecordOf(*m_Scene, piste).Trail.FirstSegment;
        auto& guests = Guests::Ensure(*m_Scene);
        guests.Occupancy[segment] = 1;
        const auto cash = Cash(*m_Scene);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ piste }));
        ASSERT_TRUE(Stands(*m_Scene, piste));
        EXPECT_TRUE(RecordOf(*m_Scene, piste).Leaving);
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Red) << "nobody new starts down it";
        EXPECT_EQ(Cash(*m_Scene), cash) << "paid when it goes";
        ExpectRefusal(*m_Scene, C::kDemolish, piste, "going already");

        // Undo takes the newest step back: it opens again as it was.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_FALSE(RecordOf(*m_Scene, piste).Leaving);
        EXPECT_EQ(RecordOf(*m_Scene, piste).Status, C::Lifecycle::Green);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ piste }));
        AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + 300);
        EXPECT_TRUE(Stands(*m_Scene, piste)) << "one is still on the way down";

        // Saved while it waits, and it still goes after loading.
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        EXPECT_TRUE(RecordOf(*copy, piste).Leaving);
        EXPECT_TRUE(RecordOf(*copy, piste).WasOpen);

        for (auto scene : { m_Scene, copy })
        {
            Guests::Ensure(*scene).Occupancy.erase(segment);
            AdvanceTo(*scene, Clock::Now(*scene) + 120);
            EXPECT_FALSE(Stands(*scene, piste));
            EXPECT_TRUE(Stands(*scene, tow.Record));
            EXPECT_TRUE(N::Find(*scene)->GetPistes().empty());
            EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*scene)), "");
        }
        EXPECT_EQ(StateDigest::Compute(*copy), StateDigest::Compute(*m_Scene));
    }

    // A piste another one branches off and comes back to: each goes without the other, in both orders.
    TEST_F(KestrelTakingAway, APisteGoesAndTheOneThatBranchesOffItStays)
    {
        for (const bool mainFirst : { true, false })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartResort(*scene);
            const u64 main = BuildPiste(*scene, "Main", 0, 0, { { 4000, 10000 }, { 9000, 10000 }, { 17000, 10000 }, { 22000, 10000 } });
            const auto& nodes = RecordOf(*scene, main).Trail;
            const u64 branch = BuildPiste(*scene, "Branch", nodes.FirstNode + 1, nodes.FirstNode + 2, { { 9000, 10000 }, { 13000, 15000 }, { 17000, 10000 } });
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kDemolish, C::ObjectCommand{ mainFirst ? main : branch }));
            EXPECT_TRUE(Stands(*scene, mainFirst ? branch : main));
            EXPECT_EQ(N::Find(*scene)->GetPistes().size(), 1u);
            EXPECT_EQ(N::Find(*scene)->GetGraph(), N::Find(*scene)->BuildGraph());
            const auto saved = SaveGameSerializer::CaptureSceneState(*scene);
            auto copy = Scene::Create();
            copy->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
            ASSERT_NO_FATAL_FAILURE(Apply(*copy, C::kDemolish, C::ObjectCommand{ mainFirst ? branch : main }));
            EXPECT_TRUE(C::Find(*copy)->Records.IsEmpty());
            EXPECT_TRUE(N::Find(*copy)->GetGraph().Segments.empty());
        }
    }

    TEST_F(KestrelTakingAway, UndoTakesALiftBackAlthoughAPisteJoinsIt)
    {
        StartResort(*m_Scene);
        const auto start = Cash(*m_Scene);
        const auto tow = BuildTow(*m_Scene, { 60, 40 }, { 60, 200 });
        const auto withTow = Cash(*m_Scene);
        const u64 piste = BuildPiste(*m_Scene, "Home", tow.Top, tow.Bottom, { { 6000, 20000 }, { 10000, 20500 }, { 12000, 12000 }, { 10000, 3500 }, { 6000, 4000 } });
        const auto withBoth = Cash(*m_Scene);

        // In the order they were built, newest first, both come back as they were.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(Cash(*m_Scene), start);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{}));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{}));
        EXPECT_EQ(Cash(*m_Scene), withBoth);
        EXPECT_EQ(N::Find(*m_Scene)->GetGraph().Nodes.at(tow.Top).Outgoing.size(), 1u);

        // The lift first: all its money comes back and the piste stays.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ tow.Record }));
        EXPECT_EQ(Cash(*m_Scene), withBoth + (start - withTow));
        EXPECT_TRUE(Stands(*m_Scene, piste));
        EXPECT_FALSE(Submit(*m_Scene, C::kRedo, C::ObjectCommand{}).Accepted) << "nothing to do again: it was taken away";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ piste }));
        EXPECT_EQ(Cash(*m_Scene), start);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kRedo, C::ObjectCommand{ piste }));
        EXPECT_TRUE(Stands(*m_Scene, piste));
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
        // A lift on the ends of the piste that came back.
        EXPECT_TRUE(BuildTow(*m_Scene, { 60, 40 }, { 60, 200 }).Record);
    }
} // namespace Kestrel::Tests
