// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelPisteNetworkComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace PisteNetwork;

    namespace
    {
        constexpr std::string_view kBlue = "kestrel.piste_rule.eu_blue";
        constexpr std::string_view kRed = "kestrel.piste_rule.eu_red";
        constexpr std::string_view kBlack = "kestrel.piste_rule.eu_black";

        constexpr std::array kNodes{
            Node{ 1, { 0, 0 }, NodeKind::LiftStation },
            Node{ 2, { 0, 10'000 } },
            Node{ 3, { -10'000, 20'000 } },
            Node{ 4, { 0, 30'000 } },
            Node{ 5, { 0, 40'000 }, NodeKind::LiftStation },
            Node{ 6, { 12'000, 25'000 }, NodeKind::Access },
        };

        template<typename T>
        void Edit(Scene& scene, std::string_view command, const T& payload)
        {
            auto& queue = scene.GetGameState().Commands;
            const auto receipt = queue.Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            ASSERT_EQ(queue.ApplyPending(scene), 1u);
            const auto outcome = queue.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << outcome.Reason;
            const auto* network = Find(scene);
            ASSERT_NE(network, nullptr);
            ASSERT_EQ(network->GetGraph(), network->BuildGraph());
        }

        CorridorEdit CorridorBetween(Link link, Point from, Point to)
        {
            CorridorEdit corridor;
            corridor.Edge = link;
            corridor.SampleCount = 2;
            corridor.Samples[0] = { from, 1000, 1400 };
            corridor.Samples[1] = { to, 0, 1000 };
            return corridor;
        }

        CorridorEdit CorridorBetween(Link link)
        {
            return CorridorBetween(link, kNodes[link.From - 1].Position, kNodes[link.To - 1].Position);
        }

        PisteEdit Piste(Id id, std::string_view name, std::initializer_list<Id> segments,
                        std::string_view assessed, std::string_view advertised, std::string_view current)
        {
            PisteEdit record;
            record.Key = id;
            record.SegmentCount = static_cast<u32>(segments.size());
            std::ranges::copy(segments, record.Segments.begin());
            std::ranges::copy(name, record.Name.begin());
            std::ranges::copy(assessed, record.Assessed.begin());
            std::ranges::copy(advertised, record.Advertised.begin());
            std::ranges::copy(current, record.Current.begin());
            return record;
        }

        void BranchingResort(Scene& scene, bool reverseInsertion = false)
        {
            // These fixtures submit commands before the first runtime step.
            scene.PinGameContent();
            auto nodes = kNodes;
            std::array links{
                Link{ 10, 1, 2, 10, 40 },
                Link{ 11, 2, 3, 20, 20 },
                Link{ 12, 3, 4, 20, 20 },
                Link{ 13, 2, 4, 15, 15 },
                Link{ 14, 4, 5, 10, 50 },
            };
            if (reverseInsertion)
            {
                std::ranges::reverse(nodes);
                std::ranges::reverse(links);
            }
            for (const Node& node : nodes)
                ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditNode, node));
            for (const Link& link : links)
                ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditCorridor, CorridorBetween(link)));
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditLift, Link{ 30, 5, 1, 30, 60 }));
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditPiste, Piste(1, "Red traverse", { 10, 11, 12, 14 }, kRed, kRed, kRed)));
            ASSERT_NO_FATAL_FAILURE(Edit(scene, kEditPiste, Piste(2, "Black shortcut", { 10, 13, 14 }, kBlack, kRed, kBlack)));
        }

        std::vector<Id> Segments(const Path& path)
        {
            return { path.Segments.begin(), path.Segments.end() };
        }

        bool HasReason(const TArray<GeometryIssue>& issues, GeometryReason reason)
        {
            return std::ranges::any_of(issues, [reason](const auto& issue)
                                       { return issue.Reason == reason && !Describe(reason).empty(); });
        }

        // Counts bytes from a simulated position in the component block, so
        // the size boundary can be exercised without allocating 100 MiB.
        class OffsetArchive : public FArchive
        {
          public:
            explicit OffsetArchive(i64 offset)
                : m_Offset(offset)
            {
                SetIsSaving(true);
            }

            void Serialize(void*, i64 size) override
            {
                m_Offset += size;
            }

            [[nodiscard]] i64 Tell() override
            {
                return m_Offset;
            }

          private:
            i64 m_Offset;
        };
    } // namespace

    using KestrelPisteNetwork = KestrelSceneTest;

    TEST_F(KestrelPisteNetwork, NamedPistesShareCapacityAndTrafficButKeepIndependentRatings)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kSetTraffic, TrafficEdit{ 10, 8 }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kSetTraffic, TrafficEdit{ 13, 2 }));
        const auto& network = *Find(*m_Scene);
        ASSERT_EQ(network.GetPistes().size(), 2u);
        const auto& shortcut = network.GetPistes().at(2);
        EXPECT_EQ(shortcut.Assessed, kBlack.data());
        EXPECT_EQ(shortcut.Advertised, kRed.data());
        EXPECT_EQ(shortcut.Current, kBlack.data());
        const auto totals = network.Totals(std::array<Id, 3>{ 1, 2, 2 });
        EXPECT_EQ(totals.Segments, 5u);
        EXPECT_EQ(totals.Capacity, 145u);
        EXPECT_EQ(totals.Occupancy, 10u);

        const auto path = network.FindPath({ 1, 5, 0 });
        ASSERT_TRUE(path);
        EXPECT_EQ(path->Arrival, 35u);
        EXPECT_EQ(Segments(*path), (std::vector<Id>{ 10, 13, 14 }));
        EXPECT_EQ(network.GetNodes().at(5).Kind, NodeKind::LiftStation);
        EXPECT_EQ(network.GetGraph().Segments.at(30).Kind, SegmentKind::Lift);
        EXPECT_EQ(network.FindArrival({ 5, 1, 0 }), 30u);
    }

    TEST_F(KestrelPisteNetwork, AvailabilityAndClosingTimesGateForwardAndReturnQueries)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        const auto& network = *Find(*m_Scene);
        auto shortcut = Availability::Closed;
        auto station = Availability::Open;
        const AvailabilityProvider availability = [&](ElementKind kind, Id id) -> OperatingWindow
        {
            if (kind == ElementKind::Segment && id == 13)
                return { shortcut, 120 };
            if (kind == ElementKind::Node && id == 5)
                return { station, 135 };
            if (kind == ElementKind::Segment && id == 30)
                return { Availability::Open, 130 };
            return {};
        };

        const std::array<Id, 4> occupied{ 2, 4, 5, 6 };
        for (const auto unavailable : { Availability::Closed, Availability::TestRun })
        {
            shortcut = unavailable;
            const auto detour = network.FindPath({ 2, 5, 0 }, availability);
            ASSERT_TRUE(detour);
            EXPECT_EQ(Segments(*detour), (std::vector<Id>{ 11, 12, 14 }));
            const auto stranded = network.FindStranded(occupied, 5, 100, 135, availability);
            EXPECT_EQ((std::vector<Id>{ stranded.begin(), stranded.end() }), (std::vector<Id>{ 2, 6 }));
        }

        shortcut = Availability::Open;
        EXPECT_EQ(network.FindArrival({ 2, 5, 105, 130 }, availability), 130u);
        EXPECT_FALSE(network.FindArrival({ 2, 5, 106, 130 }, availability));
        const auto stranded = network.FindStranded(occupied, 5, 105, 130, availability);
        ASSERT_EQ(stranded.Num(), 1);
        EXPECT_EQ(stranded[0], 6u);

        EXPECT_EQ(network.FindArrival({ 5, 1, 100 }, availability), 130u);
        EXPECT_FALSE(network.FindArrival({ 5, 1, 101 }, availability));
        station = Availability::TestRun;
        EXPECT_FALSE(network.FindArrival({ 5, 5, 100 }, availability));
        EXPECT_FALSE(network.FindArrival({ 5, 1, 100 }, availability));
        EXPECT_EQ(network.FindStranded(occupied, 5, 105, 130, availability).Num(), 4);
        const AvailabilityProvider knownIdsOnly = [](ElementKind, Id id)
        {
            EXPECT_NE(id, 99u);
            return OperatingWindow{};
        };
        EXPECT_EQ(network.FindStranded(occupied, 99, 0, 130, knownIdsOnly).Num(), 4);
        const u64 last = std::numeric_limits<u64>::max();
        EXPECT_EQ(network.FindArrival({ 5, 1, last - 30 }), last);
        EXPECT_FALSE(network.FindArrival({ 5, 1, last - 29 }));
    }

    TEST_F(KestrelPisteNetwork, ProfileValidationExplainsWidthGradeIntersectionsAndDanglingEnds)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        const auto rules = Content::ForScene(*m_Scene);
        ASSERT_TRUE(rules);
        const auto& network = *Find(*m_Scene);
        EXPECT_TRUE(network.ValidatePiste(2, 1000, *rules).IsEmpty());
        EXPECT_TRUE(HasReason(network.ValidatePiste(2, 1100, *rules), GeometryReason::BelowMinimumWidth));

        // A CPU-only height field with a steep central stripe. The profile uses
        // sampled elevations at the actual authored widths and positions.
        auto terrain = TerrainData::FromCPUHeights(3, { 1.f, 1.f, 1.f, .75f, .75f, .75f, 0.f, 0.f, 0.f });
        ASSERT_TRUE(terrain);
        auto steep = CorridorBetween({ 13, 2, 4, 15, 15 });
        steep.SampleCount = 3;
        steep.Samples[2] = steep.Samples[1];
        steep.Samples[1] = { { 0, 20'000 }, 0, 900 };
        for (auto& sample : std::span(steep.Samples.data(), steep.SampleCount))
        {
            const auto height = SampleHeight(*terrain, sample.Position, { -10'000, 10'000 }, { 20'000, 20'000 }, 100.f);
            ASSERT_TRUE(height);
            sample.Height = *height;
        }
        EXPECT_FALSE(SampleHeight(*terrain, { 0, 0 }, { -10'000, 10'000 }, { 20'000, 20'000 }, 100.f));
        terrain->MarkGPUModified();
        EXPECT_FALSE(SampleHeight(*terrain, { 0, 20'000 }, { -10'000, 10'000 }, { 20'000, 20'000 }, 100.f));
        const auto red = network.PreviewCorridor(steep, 1000, kRed, *rules);
        EXPECT_TRUE(HasReason(red, GeometryReason::BelowMinimumWidth));
        EXPECT_TRUE(HasReason(red, GeometryReason::AboveMaximumGradient));
        EXPECT_FALSE(HasReason(network.PreviewCorridor(steep, 900, kBlack, *rules), GeometryReason::AboveMaximumGradient));

        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 7, { -6000, 22'000 } }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 8, { 6000, 22'000 } }));
        const auto crossing = CorridorBetween({ 20, 7, 8, 15, 12 }, { -6000, 22'000 }, { 6000, 22'000 });
        const auto intersection = network.PreviewCorridor(crossing, 900, kBlue, *rules);
        EXPECT_TRUE(HasReason(intersection, GeometryReason::UnjoinedIntersection));
        EXPECT_TRUE(HasReason(intersection, GeometryReason::DanglingEnd));
        EXPECT_TRUE(HasReason(network.PreviewCorridor(steep, 900, "missing.class", *rules), GeometryReason::MissingRatingRule));
        EXPECT_TRUE(HasReason(network.PreviewCorridor(steep, 0, kBlack, *rules), GeometryReason::InvalidMinimumWidth));
        steep.SampleCount = 1;
        EXPECT_TRUE(HasReason(network.PreviewCorridor(steep, 900, kBlack, *rules), GeometryReason::InvalidCorridor));

        // Adjacent ribbons may overlap at a join. An almost parallel ribbon
        // inside the black shortcut far beyond the join is a duplicate section.
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 9, { 200, 29'000 }, NodeKind::Access }));
        const auto duplicate = CorridorBetween({ 21, 2, 9, 15, 15 }, kNodes[1].Position, { 200, 29'000 });
        EXPECT_TRUE(HasReason(network.PreviewCorridor(duplicate, 900, kBlack, *rules), GeometryReason::UnjoinedIntersection));
    }

    TEST_F(KestrelPisteNetwork, JoinApronSpansAllIntervalsNearTheRegisteredJunction)
    {
        constexpr Point bottom{ 0, 0 };
        constexpr Point join{ 10000, 0 };
        constexpr Point top{ 10000, 10000 };
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 1, bottom, NodeKind::Access }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 2, join }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 3, top, NodeKind::Access }));

        auto first = CorridorBetween({ 10, 1, 2, 10, 10 }, bottom, join);
        auto second = CorridorBetween({ 11, 2, 3, 10, 10 }, join, top);
        for (auto* edit : { &first, &second })
        {
            edit->Samples[0] = { edit->Samples[0].Position, 0, 1000 };
            edit->Samples[1] = { edit->Samples[1].Position, 0, 1000 };
            ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, *edit));
        }

        const auto rules = Content::ForScene(*m_Scene);
        ASSERT_TRUE(rules);
        const auto* network = Find(*m_Scene);
        ASSERT_NE(network, nullptr);
        EXPECT_TRUE(network->PreviewCorridor(first, 1000, kRed, *rules).IsEmpty());

        first.SampleCount = 3;
        first.Samples[2] = first.Samples[1];
        first.Samples[1] = { { 9900, 0 }, 0, 1000 };
        EXPECT_TRUE(network->PreviewCorridor(first, 1000, kRed, *rules).IsEmpty());
    }

    TEST_F(KestrelPisteNetwork, ResamplingABendPreservesTheApronAndWidthOverlap)
    {
        constexpr Point start{ 0, 0 };
        constexpr Point end{ 10000, 10000 };
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 1, start, NodeKind::Access }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 2, end, NodeKind::Access }));

        auto bend = CorridorBetween({ 10, 1, 2, 20, 10 }, start, end);
        bend.SampleCount = 3;
        bend.Samples[0] = { start, 0, 1000 };
        bend.Samples[1] = { { 10000, 0 }, 0, 1000 };
        bend.Samples[2] = { end, 0, 1000 };
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, bend));

        const auto rules = Content::ForScene(*m_Scene);
        ASSERT_TRUE(rules);
        const auto& network = *Find(*m_Scene);
        EXPECT_TRUE(network.PreviewCorridor(bend, 1000, kRed, *rules).IsEmpty());

        bend.SampleCount = 4;
        bend.Samples[3] = bend.Samples[2];
        bend.Samples[2] = bend.Samples[1];
        bend.Samples[1] = { { 9900, 0 }, 0, 1000 };
        EXPECT_TRUE(network.PreviewCorridor(bend, 1000, kRed, *rules).IsEmpty());

        bend.Samples[1] = { { 10000, 0 }, 0, 1000 };
        bend.Samples[2] = { { 9500, 0 }, 0, 1000 };
        EXPECT_TRUE(HasReason(network.PreviewCorridor(bend, 1000, kRed, *rules), GeometryReason::UnjoinedIntersection));

        constexpr Point parallelStart{ 1000, -900 };
        constexpr Point parallelEnd{ 9000, -900 };
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 3, parallelStart, NodeKind::Access }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 4, parallelEnd, NodeKind::Access }));
        auto parallel = CorridorBetween({ 11, 3, 4, 20, 10 }, parallelStart, parallelEnd);
        parallel.Samples[0] = { parallelStart, 0, 1000 };
        parallel.Samples[1] = { parallelEnd, 0, 1000 };
        EXPECT_TRUE(HasReason(network.PreviewCorridor(parallel, 1000, kRed, *rules), GeometryReason::UnjoinedIntersection));
    }

    TEST_F(KestrelPisteNetwork, EditsRebuildChangedAdjacencyAndRejectBrokenReferences)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        const auto& network = *Find(*m_Scene);
        auto& queue = m_Scene->GetGameState().Commands;
        EXPECT_FALSE(queue.Submit(*m_Scene, kRemove, Removal{ 13, ElementKind::Segment }).Accepted);
        EXPECT_FALSE(queue.Submit(*m_Scene, kEditLift, Link{ 40, 2, 5, 30, 20 }).Accepted);
        EXPECT_FALSE(queue.Submit(*m_Scene, kEditPiste, Piste(3, "Wrong direction", { 14, 13 }, kRed, kRed, kRed)).Accepted);
        EXPECT_FALSE(queue.Submit(*m_Scene, kEditPiste, Piste(3, "Unknown grade", { 10 }, kRed, "missing", kRed)).Accepted);

        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kRemove, Removal{ 2, ElementKind::Piste }));
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, CorridorBetween({ 13, 2, 6, 9, 15 })));
        EXPECT_EQ(network.FindArrival({ 1, 6, 0 }), 19u);
        EXPECT_EQ(network.FindArrival({ 1, 5, 0 }), 60u);
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kRemove, Removal{ 13, ElementKind::Segment }));
        EXPECT_FALSE(network.FindArrival({ 1, 6, 0 }));

        // Both pass submit against the same snapshot. The second must be
        // refused at the command point after its dependency was removed.
        const auto remove = queue.Submit(*m_Scene, kRemove, Removal{ 6, ElementKind::Node });
        const auto connect = queue.Submit(*m_Scene, kEditCorridor, CorridorBetween({ 13, 2, 6, 9, 15 }));
        ASSERT_TRUE(remove.Accepted);
        ASSERT_TRUE(connect.Accepted);
        EXPECT_EQ(queue.ApplyPending(*m_Scene), 1u);
        EXPECT_EQ(queue.GetOutcome(connect.Id).Status, GameCommandStatus::Refused);
        EXPECT_EQ(network.GetGraph(), network.BuildGraph());
    }

    TEST_F(KestrelPisteNetwork, EveryAuthoritativeRecordKindChangesTheDigest)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        auto previous = StateDigest::Compute(*m_Scene);
        const auto expectChanged = [&]
        {
            const auto next = StateDigest::Compute(*m_Scene);
            EXPECT_NE(previous, next);
            previous = next;
        };
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditNode, Node{ 6, { 15'000, 30'000 }, NodeKind::Access }));
        expectChanged();
        auto corridor = CorridorBetween({ 13, 2, 4, 15, 15 });
        corridor.Samples[1].Width += 1;
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditCorridor, corridor));
        expectChanged();
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditLift, Link{ 30, 5, 1, 31, 60 }));
        expectChanged();
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kEditPiste, Piste(2, "Black shortcut", { 10, 13, 14 }, kBlack, kRed, kRed)));
        expectChanged();
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kSetTraffic, TrafficEdit{ 13, 1 }));
        expectChanged();
    }

    TEST_F(KestrelPisteNetwork, SaveRestoresNetworkAndContinuesWithTheSameDigest)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        const auto initial = StateDigest::Compute(*m_Scene);
        ASSERT_NO_FATAL_FAILURE(Edit(*m_Scene, kSetTraffic, TrafficEdit{ 10, 8 }));
        const auto before = StateDigest::Compute(*m_Scene);
        EXPECT_NE(initial, before);
        const auto bytes = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(bytes.empty());

        auto resumed = Scene::Create();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*resumed, bytes));
        const auto* network = Find(*resumed);
        ASSERT_NE(network, nullptr);
        EXPECT_EQ(network->GetGraph(), Find(*m_Scene)->GetGraph());
        EXPECT_EQ(network->Occupancy(10), 8u);
        EXPECT_EQ(network->FindArrival({ 1, 5, 0 }), 35u);
        EXPECT_EQ(StateDigest::Compute(*resumed), before);
        for (Scene* scene : { m_Scene.Raw(), resumed.Raw() })
            ASSERT_NO_FATAL_FAILURE(Edit(*scene, kEditCorridor, CorridorBetween({ 13, 2, 4, 16, 15 })));
        EXPECT_EQ(StateDigest::Compute(*resumed), StateDigest::Compute(*m_Scene));

        const auto* registered = GameModuleHost::FindActiveComponent("KestrelPisteNetworkComponent");
        ASSERT_NE(registered, nullptr);
        ASSERT_TRUE(registered->SerializeSaveGame);
        KestrelPisteNetworkComponent copy{ *network };
        std::vector<u8> block;
        FMemoryWriter writer(block);
        registered->SerializeSaveGame(writer, &copy);
        ASSERT_FALSE(writer.IsError());
        ASSERT_GT(block.size(), 1u);
        auto differentScene = Scene::Create();
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*differentScene));
        ASSERT_NO_FATAL_FAILURE(Edit(*differentScene, kSetTraffic, TrafficEdit{ 10, 3 }));
        const auto& originalDestination = *Find(*differentScene);
        ASSERT_NE(originalDestination.GetGraph(), copy.State.GetGraph());
        ASSERT_NE(originalDestination.Occupancy(10), copy.State.Occupancy(10));
        const auto reject = [&](const std::vector<u8>& malformed)
        {
            KestrelPisteNetworkComponent destination{ originalDestination };
            FMemoryReader reader(malformed);
            registered->SerializeSaveGame(reader, &destination);
            EXPECT_TRUE(reader.IsError());
            EXPECT_EQ(destination.State.GetGraph(), originalDestination.GetGraph());
            EXPECT_EQ(destination.State.Occupancy(10), originalDestination.Occupancy(10));
        };
        auto malformed = block;
        malformed.pop_back();
        reject(malformed);
        malformed = block;
        malformed[0] = 0xff; // unsupported save-block version
        reject(malformed);
        malformed = block;
        malformed.push_back(0);
        reject(malformed);

        const auto oldSave = SaveGameSerializer::CaptureSceneState(*Scene::Create());
        auto empty = Scene::Create();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*empty, oldSave));
        EXPECT_EQ(Find(*empty), nullptr);
    }

    TEST_F(KestrelPisteNetwork, EvenEmptySectionHeadersMustFitTheSaveBlock)
    {
        const auto* info = GameModuleHost::FindActiveComponent("KestrelPisteNetworkComponent");
        ASSERT_NE(info, nullptr);
        ASSERT_TRUE(info->SerializeSaveGame);
        constexpr i64 kModulePayloadLimit = SaveGameSerializer::kMaxModuleComponentPayloadBytes;
        constexpr i64 kEmptySaveBytes = 8 * sizeof(u32); // two of them the opening hours' (#2294)
        KestrelPisteNetworkComponent empty;

        OffsetArchive exact(kModulePayloadLimit - kEmptySaveBytes);
        info->SerializeSaveGame(exact, &empty);
        EXPECT_FALSE(exact.IsError());
        EXPECT_EQ(exact.Tell(), kModulePayloadLimit);

        OffsetArchive over(kModulePayloadLimit - kEmptySaveBytes + 1);
        info->SerializeSaveGame(over, &empty);
        EXPECT_TRUE(over.IsError());
    }

    TEST_F(KestrelPisteNetwork, SceneYamlLeavesTheRuntimeNetworkToSaveGames)
    {
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        const auto yaml = SceneSerializer(m_Scene).SerializeToYAML();
        auto authored = Scene::Create();
        ASSERT_TRUE(SceneSerializer(authored).DeserializeFromYAML(yaml));
        EXPECT_EQ(yaml.find("Black shortcut"), std::string::npos);
        const auto* network = Find(*authored);
        ASSERT_NE(network, nullptr);
        EXPECT_TRUE(network->GetGraph().Segments.empty());
        EXPECT_TRUE(network->GetPistes().empty());
    }

    TEST_F(KestrelPisteNetwork, EquivalentEditsAndQueriesIgnoreCameraTerrainResidencyAndTimeSpeed)
    {
        auto distant = Scene::Create();
        distant->SetRenderingEnabled(false);
        Entity camera = distant->CreateEntity("Distant camera");
        camera.GetComponent<TransformComponent>().Translation = { 20000.f, 20000.f, 20000.f };
        camera.AddComponent<CameraComponent>().Primary = true;
        auto& terrain = distant->CreateEntity("Unresident terrain").AddComponent<TerrainComponent>();
        EXPECT_FALSE(terrain.m_TerrainData);

        auto& resident = m_Scene->CreateEntity("CPU-resident terrain").AddComponent<TerrainComponent>();
        resident.m_TerrainData = TerrainData::FromCPUHeights(2, { .75f, .75f, .75f, .75f });
        resident.m_HeightScale = 40.f;
        resident.m_StreamingEnabled = false;
        ASSERT_TRUE(resident.m_TerrainData);
        const auto ground = SampleTerrainGroundHeight(*m_Scene, 0.f, 0.f);
        ASSERT_TRUE(ground);
        EXPECT_FLOAT_EQ(*ground, 30.f);
        EXPECT_FALSE(SampleTerrainGroundHeight(*distant, 0.f, 0.f).has_value());

        auto& first = Clock::Ensure(*m_Scene);
        auto& second = Clock::Ensure(*distant);
        first.StepBudgetMicroseconds = second.StepBudgetMicroseconds = 0;
        first.DriveTimeOfDay = second.DriveTimeOfDay = false;
        auto& firstCommands = m_Scene->GetGameState().Commands;
        auto& secondCommands = distant->GetGameState().Commands;
        ASSERT_TRUE(firstCommands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 }).Accepted);
        ASSERT_TRUE(secondCommands.Submit(*distant, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 }).Accepted);
        EXPECT_EQ(firstCommands.ApplyPending(*m_Scene), 1u);
        EXPECT_EQ(secondCommands.ApplyPending(*distant), 1u);
        EXPECT_EQ(first.Pacing.Speed, 1u);
        EXPECT_EQ(second.Pacing.Speed, 5u);

        ASSERT_NO_FATAL_FAILURE(BranchingResort(*m_Scene));
        ASSERT_NO_FATAL_FAILURE(BranchingResort(*distant, true));
        const auto& nearNetwork = *Find(*m_Scene);
        const auto& farNetwork = *Find(*distant);
        const auto& nearCorridors = nearNetwork.GetCorridors();
        const auto& farCorridors = farNetwork.GetCorridors();
        ASSERT_EQ(nearCorridors.size(), farCorridors.size());
        EXPECT_EQ(nearCorridors.at(10).Samples[0].Height, 1000) << "the edit preserves its authored 10 m sample";
        for (const auto& [id, corridor] : nearCorridors)
        {
            const auto other = farCorridors.find(id);
            ASSERT_NE(other, farCorridors.end());
            const i32 count = corridor.Samples.Num();
            ASSERT_EQ(other->second.Samples.Num(), count);
            for (i32 i = 0; i < count; ++i)
            {
                const Sample& a = corridor.Samples[i];
                const Sample& b = other->second.Samples[i];
                EXPECT_EQ(a.Position, b.Position);
                EXPECT_EQ(a.Height, b.Height);
                EXPECT_EQ(a.Width, b.Width);
            }
        }

        constexpr u64 target = 360;
        const auto advance = [&](Scene& scene, u32 speed)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, speed });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            for (int frame = 0; frame < 3000 && Clock::Find(scene)->State.Now < target; ++frame)
                scene.OnUpdateRuntime(Timestep{ kStep });
            ASSERT_EQ(Clock::Find(scene)->State.Now, target);
        };
        ASSERT_NO_FATAL_FAILURE(advance(*m_Scene, 1));
        ASSERT_NO_FATAL_FAILURE(advance(*distant, 5));
        EXPECT_GT(m_Scene->GetSimulationTick(), distant->GetSimulationTick());
        const auto nearPath = nearNetwork.FindPath({ 1, 5, first.State.Now });
        const auto farPath = farNetwork.FindPath({ 1, 5, second.State.Now });
        ASSERT_TRUE(nearPath);
        ASSERT_TRUE(farPath);
        EXPECT_EQ(nearPath->Arrival, farPath->Arrival);
        EXPECT_EQ(Segments(*nearPath), Segments(*farPath));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*distant));
    }
} // namespace Kestrel::Tests
