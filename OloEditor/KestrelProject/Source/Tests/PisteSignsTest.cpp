// OLO_TEST_LAYER: Functional
//
// The signs on the slopes (#2186): which stand where and what they say, checked against the
// piste network; how a name fits its board; and how a text is let into the real models.
// What they look like: PisteSignsVisualEvidenceTest.cpp.
#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Signs/PisteSigns.h"
#include "Kestrel/Signs/SignEdits.h"

#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    namespace Net = PisteNetwork;
    using KestrelPisteSigns = KestrelSceneTest;

    namespace
    {
        constexpr std::string_view kBlue = "kestrel.piste_rule.eu_blue";
        constexpr std::string_view kRed = "kestrel.piste_rule.eu_red";
        constexpr std::string_view kBlack = "kestrel.piste_rule.eu_black";
        constexpr f64 kRunWidth = 12.0;

        template<sizet N>
        void CopyText(std::array<char, N>& target, std::string_view text)
        {
            target.fill('\0');
            std::ranges::copy(text.substr(0, N - 1), target.begin());
        }

        // ── Network layouts ─────────────────────────────────────────────────

        struct NodeAt
        {
            Net::Id Id;
            glm::dvec2 Position;
            Net::NodeKind Kind = Net::NodeKind::Junction;
        };
        struct RunOver
        {
            std::string Name;
            std::string_view Rating;
            std::vector<Net::Id> Nodes;
        };
        struct LiftBetween
        {
            Net::Id Bottom;
            Net::Id Top;
        };
        // At `Node` a board reads `Text` and leads towards `Next`.
        struct Arrow
        {
            Net::Id Node;
            std::string Text;
            Net::Id Next;
        };
        struct Layout
        {
            std::string Name;
            std::vector<NodeAt> Nodes;
            std::vector<RunOver> Runs;
            std::vector<LiftBetween> Lifts;
            std::vector<Arrow> Arrows; // all of them, and no others
        };

        constexpr auto kStation = Net::NodeKind::LiftStation;
        constexpr auto kAccess = Net::NodeKind::Access;
        constexpr Net::Id kFirstLift = 501;

        std::vector<Layout> TenLayouts()
        {
            return {
                { "one run",
                  { { 1, { 128, 40 }, kAccess }, { 2, { 128, 200 }, kAccess } },
                  { { "Alm", kBlue, { 1, 2 } } },
                  {},
                  { { 1, "Alm", 2 } } },
                { "a bend is no junction",
                  { { 1, { 60, 40 }, kAccess }, { 2, { 120, 110 } }, { 3, { 110, 200 }, kAccess } },
                  { { "Kehre", kRed, { 1, 2, 3 } } },
                  {},
                  { { 1, "Kehre", 2 } } },
                { "a run parts",
                  { { 1, { 128, 30 }, kAccess }, { 2, { 128, 110 } }, { 3, { 70, 200 }, kAccess }, { 4, { 190, 190 }, kAccess } },
                  { { "Nordhang", kRed, { 1, 2, 3 } }, { "Steilrinne", kBlack, { 2, 4 } } },
                  {},
                  { { 1, "Nordhang", 2 }, { 2, "Nordhang", 3 }, { 2, "Steilrinne", 4 } } },
                { "two runs meet",
                  { { 1, { 60, 30 }, kAccess }, { 2, { 190, 40 }, kAccess }, { 3, { 128, 130 } }, { 4, { 128, 220 }, kAccess } },
                  { { "West", kBlue, { 1, 3, 4 } }, { "Ost", kRed, { 2, 3 } } },
                  {},
                  { { 1, "West", 3 }, { 2, "Ost", 3 }, { 3, "West", 4 } } },
                { "a shortcut leaves and comes back",
                  { { 1, { 128, 20 }, kAccess }, { 2, { 128, 80 } }, { 3, { 128, 170 } }, { 4, { 128, 235 }, kAccess }, { 5, { 190, 125 } } },
                  { { "Main", kBlue, { 1, 2, 3, 4 } }, { "Shortcut", kRed, { 2, 5, 3 } } },
                  {},
                  { { 1, "Main", 2 }, { 2, "Main", 3 }, { 2, "Shortcut", 5 }, { 3, "Main", 4 } } },
                { "two runs cross at a junction",
                  { { 1, { 40, 40 }, kAccess }, { 2, { 210, 40 }, kAccess }, { 3, { 128, 120 } }, { 4, { 40, 210 }, kAccess }, { 5, { 210, 210 }, kAccess } },
                  { { "Down east", kBlue, { 1, 3, 5 } }, { "Down west", kBlack, { 2, 3, 4 } } },
                  {},
                  { { 1, "Down east", 3 }, { 2, "Down west", 3 }, { 3, "Down east", 5 }, { 3, "Down west", 4 } } },
                { "a lift and the run back to it",
                  { { 1, { 60, 210 }, kStation }, { 2, { 60, 40 }, kStation }, { 3, { 150, 60 } }, { 4, { 150, 190 } } },
                  { { "Larch Meadow", kBlue, { 2, 3, 4, 1 } } },
                  { { 1, 2 } },
                  // At the station the lift's board points at the station itself: Next 1.
                  { { 2, "Larch Meadow", 3 }, { 2, "Lift 501", 3 }, { 1, "Lift 501", 1 } } },
                { "the nearer of two lifts",
                  { { 1, { 40, 220 }, kStation }, { 2, { 40, 30 }, kStation }, { 3, { 215, 150 }, kStation }, { 4, { 215, 25 }, kStation }, { 5, { 128, 90 } } },
                  { { "To one", kBlue, { 2, 5, 1 } }, { "To two", kRed, { 5, 3 } } },
                  { { 1, 2 }, { 3, 4 } },
                  { { 2, "To one", 5 }, { 2, "Lift 502", 5 }, { 5, "To one", 1 }, { 5, "To two", 3 }, { 5, "Lift 502", 3 }, { 1, "Lift 501", 1 }, { 3, "Lift 502", 3 } } },
                { "three ways from the top",
                  { { 1, { 128, 90 }, kAccess }, { 2, { 40, 200 }, kAccess }, { 3, { 128, 220 }, kAccess }, { 4, { 220, 200 }, kAccess } },
                  { { "Left", kBlue, { 1, 2 } }, { "Middle", kRed, { 1, 3 } }, { "Right", kBlack, { 1, 4 } } },
                  {},
                  { { 1, "Left", 2 }, { 1, "Middle", 3 }, { 1, "Right", 4 } } },
                { "one goes on where another ends",
                  { { 1, { 30, 128 }, kAccess }, { 2, { 120, 128 } }, { 3, { 225, 100 }, kAccess } },
                  { { "Upper", kRed, { 1, 2 } }, { "Lower", kBlue, { 2, 3 } } },
                  {},
                  { { 1, "Upper", 2 }, { 2, "Lower", 3 } } },
            };
        }

        std::map<Net::Id, glm::dvec2> BuildNetwork(Scene& scene, const Layout& layout)
        {
            std::map<Net::Id, glm::dvec2> nodes;
            const auto cm = [](glm::dvec2 p)
            { return Net::Point{ static_cast<i32>(std::lround(p.x * 100.0)), static_cast<i32>(std::lround(p.y * 100.0)) }; };
            for (const NodeAt& node : layout.Nodes)
            {
                Apply(scene, Net::kEditNode, Net::Node{ node.Id, cm(node.Position), node.Kind });
                nodes[node.Id] = node.Position;
            }
            Net::Id segment = 101;
            Net::Id key = 1;
            for (const RunOver& run : layout.Runs)
            {
                Net::PisteEdit piste;
                piste.Key = key++;
                for (sizet i = 1; i < run.Nodes.size(); ++i)
                {
                    Net::CorridorEdit corridor;
                    const auto a = nodes.at(run.Nodes[i - 1]);
                    const auto b = nodes.at(run.Nodes[i]);
                    corridor.Edge = { segment, run.Nodes[i - 1], run.Nodes[i], static_cast<u32>(std::ceil(glm::length(b - a) / 6.0)), 50 };
                    corridor.SampleCount = 2;
                    corridor.Samples[0] = { cm(a), 0, static_cast<u32>(kRunWidth * 100.0) };
                    corridor.Samples[1] = { cm(b), 0, static_cast<u32>(kRunWidth * 100.0) };
                    Apply(scene, Net::kEditCorridor, corridor);
                    piste.Segments[piste.SegmentCount++] = segment++;
                }
                CopyText(piste.Name, run.Name);
                CopyText(piste.Assessed, run.Rating);
                CopyText(piste.Advertised, run.Rating);
                CopyText(piste.Current, run.Rating);
                Apply(scene, Net::kEditPiste, piste);
            }
            Net::Id lift = kFirstLift;
            for (const LiftBetween& line : layout.Lifts)
                Apply(scene, Net::kEditLift, Net::Link{ lift++, line.Bottom, line.Top, 120, 400 });
            return nodes;
        }

        f64 Degrees(glm::dvec2 a, glm::dvec2 b)
        {
            return std::acos(std::clamp(glm::dot(glm::normalize(a), glm::normalize(b)), -1.0, 1.0)) * 180.0 / std::numbers::pi;
        }

        // Metres from a point to the edge of the nearest run, negative inside, straight from the
        // network's own samples.
        f64 ToRunEdge(const Net::Network& network, glm::dvec2 p)
        {
            f64 best = std::numeric_limits<f64>::max();
            for (const auto& [id, corridor] : network.GetCorridors())
            {
                for (i32 i = 1; i < corridor.Samples.Num(); ++i)
                {
                    const glm::dvec2 a = glm::dvec2(corridor.Samples[i - 1].Position.X, corridor.Samples[i - 1].Position.Z) * 0.01;
                    const glm::dvec2 b = glm::dvec2(corridor.Samples[i].Position.X, corridor.Samples[i].Position.Z) * 0.01;
                    const f64 t = std::clamp(glm::dot(p - a, b - a) / glm::dot(b - a, b - a), 0.0, 1.0);
                    best = std::min(best, glm::length(p - glm::mix(a, b, t)) - std::lerp(corridor.Samples[i - 1].Width, corridor.Samples[i].Width, t) * 0.005);
                }
            }
            return best;
        }

        void ExpectSoundPlaces(const Scene& scene, const Signs::Layout& signs, const std::string& name)
        {
            const auto* network = Net::Find(scene);
            ASSERT_NE(network, nullptr);
            const auto onGround = [&](glm::vec3 p)
            {
                const auto ground = C::GroundHeight(scene, { p.x, p.z });
                ASSERT_TRUE(ground) << name;
                EXPECT_NEAR(p.y, *ground, 0.01f) << name << ": a sign in the air or under the snow";
            };
            for (const auto& marker : signs.Markers)
            {
                onGround(marker.Position);
                const f64 edge = ToRunEdge(*network, { marker.Position.x, marker.Position.z });
                EXPECT_GE(edge, -0.61) << name << ": a marker inside a run";
                EXPECT_LE(edge, 0.05) << name << ": a marker away from its run";
            }
            for (const auto& post : signs.Posts)
            {
                onGround(post.Position);
                EXPECT_GE(ToRunEdge(*network, { post.Position.x, post.Position.z }), -0.41) << name << ": a signpost inside a run";
            }
        }

        // The direction a board's point really shows: its model points along +X.
        glm::dvec2 Shown(const Signs::Board& board)
        {
            return { std::cos(static_cast<f64>(board.Yaw)), -std::sin(static_cast<f64>(board.Yaw)) };
        }

        const Signs::Signpost* PostAt(const Signs::Layout& signs, Net::Id node)
        {
            const auto it = std::ranges::find(signs.Posts, node, &Signs::Signpost::Node);
            return it == signs.Posts.end() ? nullptr : &*it;
        }

        Net::TrailCommand Trail(std::string_view name, std::string_view rating, std::initializer_list<Net::Point> points, Net::Id from = 0, Net::Id to = 0)
        {
            Net::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId(rating);
            trail.From = from;
            trail.To = to;
            for (const auto point : points)
            {
                trail.WidthsCm[trail.Count] = static_cast<u32>(kRunWidth * 100.0);
                trail.Points[trail.Count++] = point;
            }
            CopyText(trail.Name, name);
            return trail;
        }

        void BuildTrail(Scene& scene, Net::TrailCommand trail)
        {
            const auto quote = C::GetTrailPreview(scene, trail);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            Apply(scene, Net::kBuildTrail, trail);
        }

        std::multiset<std::string> Texts(const Signs::Layout& signs)
        {
            std::multiset<std::string> texts;
            for (const auto& post : signs.Posts)
            {
                for (const auto& board : post.Boards)
                    texts.insert(board.Text.ToStdString());
            }
            return texts;
        }

        i32 Instances(Scene& scene, const Signs::World& world, std::string_view name)
        {
            i32 count = 0;
            for (const auto& batch : world.Batches)
            {
                auto owner = scene.TryGetEntityWithUUID(UUID(batch.Owner));
                if (owner && owner->GetName() == name)
                    count += owner->GetComponent<InstancedMeshComponent>().Instances.Num();
            }
            return count;
        }
    } // namespace

    // Acceptance of #2186: the arrows, against the run network, for ten layouts.
    TEST_F(KestrelPisteSigns, EveryArrowPointsWhereItsRunGoesInTenLayouts)
    {
        const auto layouts = TenLayouts();
        ASSERT_EQ(layouts.size(), 10u);
        for (const Layout& layout : layouts)
        {
            SCOPED_TRACE(layout.Name);
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            SetupConstructionSite(*scene);
            const auto nodes = BuildNetwork(*scene, layout);
            ASSERT_FALSE(HasFatalFailure());

            Signs::Layout signs;
            ASSERT_TRUE(Signs::BuildLayout(*scene, signs));
            ExpectSoundPlaces(*scene, signs, layout.Name);

            std::multiset<std::pair<Net::Id, std::string>> expected;
            for (const Arrow& arrow : layout.Arrows)
                expected.emplace(arrow.Node, arrow.Text);
            std::multiset<std::pair<Net::Id, std::string>> actual;
            for (const auto& post : signs.Posts)
            {
                for (const auto& board : post.Boards)
                    actual.emplace(post.Node, board.Text.ToStdString());
            }
            EXPECT_EQ(actual, expected);

            for (const Arrow& arrow : layout.Arrows)
            {
                SCOPED_TRACE(arrow.Text + " at node " + std::to_string(arrow.Node));
                const auto* post = PostAt(signs, arrow.Node);
                ASSERT_NE(post, nullptr);
                const auto board = std::ranges::find_if(post->Boards, [&](const Signs::Board& row)
                                                        { return row.Text.ToView() == arrow.Text; });
                ASSERT_NE(board, post->Boards.end());
                const glm::dvec2 from = arrow.Node == arrow.Next ? glm::dvec2(post->Position.x, post->Position.z) : nodes.at(arrow.Node);
                const glm::dvec2 truth = nodes.at(arrow.Next) - from;
                EXPECT_LT(Degrees(glm::dvec2(board->Heading), truth), 1.0);
                // The board itself may lean, to show its face to somebody who comes down.
                EXPECT_LT(Degrees(Shown(*board), truth), 34.0);
                const f64 toReader = Degrees(Shown(*board), glm::dvec2(post->Approach));
                EXPECT_GT(toReader, 26.0);
                EXPECT_LT(toReader, 154.0);
            }
            // Two arrows at one post keep their order from left to right.
            for (const auto& post : signs.Posts)
            {
                const auto side = [&](glm::dvec2 way)
                { return std::atan2(post.Approach.x * way.y - post.Approach.y * way.x, post.Approach.x * way.x + post.Approach.y * way.y); };
                for (const auto& a : post.Boards)
                {
                    for (const auto& b : post.Boards)
                    {
                        if (side(glm::dvec2(a.Heading)) + 1.1 < side(glm::dvec2(b.Heading)))
                        {
                            EXPECT_LT(side(Shown(a)), side(Shown(b))) << a.Text.ToView() << " and " << b.Text.ToView();
                        }
                    }
                }
            }
        }
    }

    // Acceptance: build two runs that meet, name them, and the signs are right without a
    // click; rename and close one, and they follow.
    TEST_F(KestrelPisteSigns, SignsFollowBuildRenameRegradeCloseAndDemolish)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        Signs::World world;
        Signs::Present(*m_Scene, world, false);
        EXPECT_TRUE(world.Batches.empty()) << "no runs, no signs";

        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, Trail("Großer Bär", kRed, { { 4000, 10000 }, { 9000, 10000 }, { 17000, 10000 }, { 22000, 10000 } })));
        const u64 first = site.Records.Last().Id;
        const u64 piste = site.Records.Last().Trail.Piste;
        Net::Id junction = 0;
        for (const auto& [id, node] : Net::Find(*m_Scene)->GetNodes())
        {
            if (node.Position == Net::Point{ 9000, 10000 })
                junction = id;
        }
        ASSERT_NE(junction, 0u);
        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, Trail("Alm", kBlue, { { 9000, 10000 }, { 13000, 17000 }, { 18000, 20000 } }, junction)));
        const u64 second = site.Records.Last().Id;

        const auto before = StateDigest::Compute(*m_Scene);
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before) << "signs are presentation";
        EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*m_Scene), saved) << "nothing about the signs is saved";
        EXPECT_EQ(Texts(world.Signs), (std::multiset<std::string>{ "Großer Bär", "Großer Bär", "Alm" }));
        const auto* post = PostAt(world.Signs, junction);
        ASSERT_NE(post, nullptr);
        ASSERT_EQ(post->Boards.Num(), 2);
        EXPECT_EQ(post->Boards[0].Colour, Signs::Style::Red);
        EXPECT_EQ(post->Boards[0].Number, piste);
        EXPECT_EQ(post->Boards[1].Colour, Signs::Style::Blue);
        EXPECT_GT(world.Signs.Markers.Num(), 8);

        // Newly built runs are still closed. The rope hangs once, at the open end of the snow.
        const auto roped = [&]()
        {
            std::map<u64, i32> boards;
            for (const auto& rope : world.Signs.Ropes)
                boards[rope.Segment] += rope.WithBoard ? 1 : 0;
            return boards;
        };
        EXPECT_EQ(roped().size(), 1u) << "the second run starts behind the first one's rope";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ first }));
        Signs::Present(*m_Scene, world, false);
        ASSERT_EQ(roped().size(), 1u);
        EXPECT_EQ(roped().begin()->first, site.Records.Last().Trail.FirstSegment) << "now the closed branch has one";
        EXPECT_EQ(roped().begin()->second, 1);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ second }));
        Signs::Present(*m_Scene, world, false);
        EXPECT_TRUE(world.Signs.Ropes.IsEmpty());

        // Close, rename, regrade.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kClose, C::ObjectCommand{ second }));
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(world.Signs.Ropes.Num(), Instances(*m_Scene, world, "Closed run ropes"));
        EXPECT_GE(world.Signs.Ropes.Num(), 2);
        auto edit = Trail("Himmelsleiter", kBlack, { { 9000, 10000 }, { 13000, 17000 }, { 18000, 20000 } }, junction);
        edit.Edit = second;
        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, edit));
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(Texts(world.Signs), (std::multiset<std::string>{ "Großer Bär", "Großer Bär", "Himmelsleiter" }));
        EXPECT_TRUE(std::ranges::none_of(world.Signs.Markers, [](const auto& marker)
                                         { return marker.Colour == Signs::Style::Blue; }));

        // Longer: the old markers stay where they were, new ones follow.
        const auto markers = world.Signs.Markers;
        auto longer = Trail("Himmelsleiter", kBlack, { { 9000, 10000 }, { 13000, 17000 }, { 18000, 20000 }, { 23000, 23000 } }, junction);
        longer.Edit = second;
        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, longer));
        Signs::Present(*m_Scene, world, false);
        EXPECT_GT(world.Signs.Markers.Num(), markers.Num());
        for (const auto& old : markers)
        {
            EXPECT_TRUE(std::ranges::any_of(world.Signs.Markers, [&](const auto& marker)
                                            { return marker.Piste == old.Piste && glm::distance(marker.Position, old.Position) < 1e-3f; }));
        }

        const auto count = world.Batches.size();
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ second }));
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(Texts(world.Signs), (std::multiset<std::string>{ "Großer Bär" }));
        EXPECT_LT(world.Batches.size(), count);
    }

    TEST_F(KestrelPisteSigns, TheSameResortHasTheSameSignsAndAnOwnerThatVanishesComesBack)
    {
        SetupConstructionSite(*m_Scene);
        BuildNetwork(*m_Scene, TenLayouts()[7]);
        Signs::Layout a;
        Signs::Layout b;
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, a));
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, b));
        EXPECT_EQ(a.Fingerprint(), b.Fingerprint());

        Signs::World world;
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(Instances(*m_Scene, world, "Piste markers"), a.Markers.Num());
        EXPECT_EQ(Instances(*m_Scene, world, "Signposts"), a.Posts.Num());
        const auto batches = world.Batches.size();
        m_Scene->DestroyEntity(*m_Scene->TryGetEntityWithUUID(UUID(world.Batches[0].Owner)));
        Signs::Present(*m_Scene, world, false);
        EXPECT_EQ(world.Batches.size(), batches);
        EXPECT_EQ(Instances(*m_Scene, world, "Piste markers"), a.Markers.Num());
    }

    // The player moves one sign and takes another away: both are saved, nothing else moves,
    // and a run that takes over an old one's number starts with its own signs.
    TEST_F(KestrelPisteSigns, MovedAndRemovedSignsAreSavedAndOnlyThatRunKeepsThem)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        const auto trail = Trail("Alm", kBlue, { { 4000, 10000 }, { 22000, 10000 } });
        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, trail));
        const u64 record = site.Records.Last().Id;
        Signs::Layout before;
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, before));
        ASSERT_EQ(before.Posts.Num(), 1);
        ASSERT_GE(before.Markers.Num(), 6);
        const auto post = before.Posts[0];
        const auto marker = before.Markers[2];
        const auto digest = StateDigest::Compute(*m_Scene);

        const auto edit = [](Signs::EditAction action, u64 sign, glm::dvec2 at = {})
        {
            return Signs::SignCommand{ sign, static_cast<i32>(std::lround(at.x * 100.0)), static_cast<i32>(std::lround(at.y * 100.0)), static_cast<u32>(action), 0 };
        };
        const auto refuses = [&](const Signs::SignCommand& command, std::string_view reason)
        {
            const auto receipt = Submit(*m_Scene, Signs::kEditCommand, command);
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
        };
        using enum Signs::EditAction;
        refuses(edit(RestoreAll, 0), "where the game put it");
        refuses(edit(Remove, 12345), "is gone");
        refuses(edit(Move, post.Id, { post.Position.x + 5.0, 100.0 }), "People ski there");
        refuses(edit(Move, post.Id, { post.Position.x, post.Position.z + (post.Position.z > 100.0f ? 40.0 : -40.0) }), "within 30 m");

        const glm::dvec2 to(post.Position.x, post.Position.z + (post.Position.z > 100.0f ? 6.0 : -6.0));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Signs::kEditCommand, edit(Move, post.Id, to)));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Signs::kEditCommand, edit(Remove, marker.Id)));
        const auto check = [&](const Scene& scene)
        {
            Signs::Layout after;
            ASSERT_TRUE(Signs::BuildLayout(scene, after));
            ASSERT_EQ(after.Posts.Num(), 1);
            EXPECT_NEAR(after.Posts[0].Position.z, to.y, 0.01);
            ASSERT_EQ(after.Markers.Num(), before.Markers.Num() - 1);
            for (const auto& row : after.Markers)
            {
                const auto same = std::ranges::find(before.Markers, row.Id, &Signs::Marker::Id);
                ASSERT_NE(same, before.Markers.end());
                EXPECT_LT(glm::distance(same->Position, row.Position), 1e-4f) << "another marker moved";
            }
        };
        check(*m_Scene);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest) << "signs are presentation";
        const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto copy = Scene::Create();
        copy->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*copy, saved));
        check(*copy);

        // Undone and drawn elsewhere, the run has the same number and all of its own signs.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ record }));
        ASSERT_NO_FATAL_FAILURE(BuildTrail(*m_Scene, Trail("Neu", kBlue, { { 4000, 14000 }, { 22000, 14000 } })));
        Signs::Layout fresh;
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, fresh));
        EXPECT_EQ(fresh.Markers.Num(), before.Markers.Num());

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Signs::kEditCommand, edit(RestoreAll, 0)));
        EXPECT_TRUE(Signs::EditsOf(*m_Scene).empty());
    }

    TEST_F(KestrelPisteSigns, SignsKeepOutOfBuildingsAndNameTheNearestFood)
    {
        auto& site = SetupConstructionSite(*m_Scene);
        // A hut right beside the junction, where a post would like to stand.
        auto hut = Request(128.0f + 11.0f);
        hut.Points[0].y = 110.0f;
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, hut));
        const u64 id = site.Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(BuildNetwork(*m_Scene, TenLayouts()[2]));
        Signs::Layout signs;
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, signs));
        EXPECT_FALSE(Texts(signs).contains("Hut")) << "it has not opened yet";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kTest, C::ObjectCommand{ id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + site.TestDurationSeconds));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ id }));
        ASSERT_TRUE(Signs::BuildLayout(*m_Scene, signs));
        ExpectSoundPlaces(*m_Scene, signs, "beside a hut");
        const auto* post = PostAt(signs, 2);
        ASSERT_NE(post, nullptr);
        const auto board = std::ranges::find_if(post->Boards, [](const Signs::Board& row)
                                                { return row.Text.ToView() == "Hut"; });
        ASSERT_NE(board, post->Boards.end());
        EXPECT_EQ(board->Colour, Signs::Style::Plain);
        const glm::dvec2 centre(site.Records[0].Center.x, site.Records[0].Center.z);
        const glm::dvec2 half = glm::dvec2(site.Records[0].Size.x, site.Records[0].Size.z) * 0.5;
        EXPECT_LT(Degrees(glm::dvec2(board->Heading), centre - glm::dvec2(post->Position.x, post->Position.z)), 1.0);
        const auto inside = [&](glm::vec3 p)
        { return std::abs(p.x - centre.x) < half.x + 0.45 && std::abs(p.z - centre.y) < half.y + 0.45; };
        for (const auto& marker : signs.Markers)
            EXPECT_FALSE(inside(marker.Position));
        for (const auto& row : signs.Posts)
            EXPECT_FALSE(inside(row.Position));
    }

    // ── Lettering ───────────────────────────────────────────────────────────

    TEST(KestrelSignLettering, NamesOfEveryLengthStayOnTheBoard)
    {
        const Signs::Field& name = Signs::BoardFields(Signs::Style::Blue)[1];
        ASSERT_FALSE(name.IsNumber);
        struct Case
        {
            std::string_view Text;
            u32 Lines;
            bool Shortened;
        };
        const std::array cases{
            Case{ "Alm", 1, false },
            Case{ "Talabfahrt", 1, false },
            Case{ "Übergossene Alm", 1, false },
            Case{ "Große Çîrque-Åbfahrt über den Rücken ab", 2, false },  // 39 letters
            Case{ "Donaudampfschifffahrtsgesellschaftsrinne", 2, false }, // 40, one word
            Case{ "Die sehr lange Abfahrt von der Bergstation bis hinunter in das hinterste Tal der Welt", 2, true },
        };
        for (const Case& row : cases)
        {
            SCOPED_TRACE(row.Text);
            const auto lettering = Signs::LayOutText(row.Text, name.Size, name.CapHeight, name.Lines);
            ASSERT_FALSE(lettering.Strokes.IsEmpty());
            EXPECT_EQ(lettering.Lines, row.Lines);
            EXPECT_EQ(lettering.Shortened, row.Shortened);
            const auto bounds = lettering.Bounds();
            EXPECT_GE(bounds.x, -0.5f * name.Size.x - 1e-4f);
            EXPECT_LE(bounds.z, 0.5f * name.Size.x + 1e-4f);
            EXPECT_GE(bounds.y, -0.5f * name.Size.y - 1e-4f);
            EXPECT_LE(bounds.w, 0.5f * name.Size.y + 1e-4f);
            EXPECT_NEAR(bounds.x + bounds.z, 0.0f, 0.004f) << "centred";
            EXPECT_GE(lettering.CapHeight, 0.028f) << "readable at three metres";
        }
        EXPECT_TRUE(Signs::LayOutText("  ", name.Size, name.CapHeight, 2).Strokes.IsEmpty());
        EXPECT_TRUE(Signs::LayOutText("Alm", { 0.0f, 0.1f }, name.CapHeight, 2).Strokes.IsEmpty());
    }

    TEST(KestrelSignLettering, NumbersOfThreeFiguresFitTheDiscAndTheBoard)
    {
        for (const auto* field : { &Signs::MarkerFields(Signs::Style::Red)[0], &Signs::BoardFields(Signs::Style::Red)[0] })
        {
            ASSERT_TRUE(field->IsNumber);
            for (const std::string_view number : { "1", "8", "12", "88", "100", "999" })
            {
                const auto lettering = Signs::LayOutText(number, field->Size, field->CapHeight, field->Lines);
                ASSERT_FALSE(lettering.Strokes.IsEmpty()) << number;
                EXPECT_FALSE(lettering.Shortened) << number;
                const auto bounds = lettering.Bounds();
                EXPECT_LE(bounds.z - bounds.x, field->Size.x + 1e-4f) << number;
                EXPECT_LE(bounds.w - bounds.y, field->Size.y + 1e-4f) << number;
            }
        }
    }

    TEST(KestrelSignLettering, AccentsAreDrawnAndUnknownLettersAreQuestionMarks)
    {
        const glm::vec2 size(10.0f, 1.0f);
        const auto strokes = [&](std::string_view text)
        { return Signs::LayOutText(text, size, 0.3f, 1).Strokes.Num(); };
        const i32 plain = strokes("U");
        for (const std::string_view accented : { "Ü", "Ú", "Ù", "Û", "Ũ", "Ů", "Ű", "Ū", "Ŭ", "Ų" })
            EXPECT_GT(strokes(accented), plain) << accented;
        EXPECT_EQ(strokes("ü"), strokes("Ü")) << "capitals only";
        EXPECT_EQ(strokes("U\xCC\x88"), strokes("Ü")) << "a decomposed name reads the same";
        EXPECT_GT(strokes("ß"), 0);
        // Every letter of Latin-1 and Latin Extended-A has its own form.
        const i32 unknown = strokes("\xE4\xBD\xA0"); // a Han character
        EXPECT_EQ(unknown, strokes("?"));
        const auto same = [&](std::string_view a, std::string_view b)
        {
            const auto x = Signs::LayOutText(a, size, 0.3f, 1);
            const auto y = Signs::LayOutText(b, size, 0.3f, 1);
            return x.Strokes.Num() == y.Strokes.Num() &&
                   std::ranges::equal(x.Strokes, y.Strokes, [](const auto& p, const auto& q)
                                      { return glm::length(p.A - q.A) < 1e-5f && glm::length(p.B - q.B) < 1e-5f; });
        };
        for (u32 code = 0xC0; code <= 0x17F; ++code)
        {
            if (code == 0xD7 || code == 0xF7) // times and divide
                continue;
            const std::string letter{ static_cast<char>(0xC0 | (code >> 6)), static_cast<char>(0x80 | (code & 0x3F)) };
            EXPECT_FALSE(same(letter, "?")) << letter;
        }
    }

    // ── The text in the models ──────────────────────────────────────────────

    namespace
    {
        // A model of the art pipeline, read straight from its files: one mesh, no transform.
        Signs::Triangles ReadModel(const std::filesystem::path& file)
        {
            Signs::Triangles out;
            std::ifstream json(file);
            const auto gltf = nlohmann::json::parse(json, nullptr, false);
            std::ifstream bin(std::filesystem::path(file).replace_extension(".bin"), std::ios::binary);
            const std::vector<char> bytes((std::istreambuf_iterator<char>(bin)), std::istreambuf_iterator<char>());
            if (gltf.is_discarded() || bytes.empty())
                return out;
            const auto& primitive = gltf["meshes"][0]["primitives"][0];
            const auto read = [&](const nlohmann::json& index, auto* target, sizet stride, sizet elements)
            {
                const auto& accessor = gltf["accessors"][index.get<sizet>()];
                const sizet offset = gltf["bufferViews"][accessor["bufferView"].get<sizet>()].value("byteOffset", 0u);
                const sizet count = accessor["count"].get<sizet>();
                ASSERT_EQ(count, elements);
                ASSERT_LE(offset + count * sizeof(*target), bytes.size());
                for (sizet i = 0; i < count; ++i)
                    std::memcpy(reinterpret_cast<char*>(target) + i * stride, bytes.data() + offset + i * sizeof(*target), sizeof(*target));
            };
            const auto& attributes = primitive["attributes"];
            const sizet count = gltf["accessors"][attributes["POSITION"].get<sizet>()]["count"].get<sizet>();
            out.Vertices.SetNum(static_cast<i32>(count));
            read(attributes["POSITION"], &out.Vertices[0].Position, sizeof(Vertex), count);
            read(attributes["NORMAL"], &out.Vertices[0].Normal, sizeof(Vertex), count);
            read(attributes["TEXCOORD_0"], &out.Vertices[0].TexCoord, sizeof(Vertex), count);
            const sizet indices = gltf["accessors"][primitive["indices"].get<sizet>()]["count"].get<sizet>();
            std::vector<u16> order(indices);
            read(primitive["indices"], order.data(), sizeof(u16), indices);
            for (const u16 index : order)
                out.Indices.Add(index);
            return out;
        }

        f64 Area(const Signs::Triangles& mesh)
        {
            f64 area = 0.0;
            for (i32 i = 0; i + 2 < mesh.Indices.Num(); i += 3)
            {
                const auto& a = mesh.Vertices[static_cast<i32>(mesh.Indices[i])].Position;
                const auto& b = mesh.Vertices[static_cast<i32>(mesh.Indices[i + 1])].Position;
                const auto& c = mesh.Vertices[static_cast<i32>(mesh.Indices[i + 2])].Position;
                area += 0.5 * glm::length(glm::cross(glm::dvec3(b - a), glm::dvec3(c - a)));
            }
            return area;
        }

        struct SignModel
        {
            std::string Spec;
            std::string Mesh;
            std::span<const Signs::Field> Fields;
        };
        std::vector<SignModel> SignModels()
        {
            using enum Signs::Style;
            const std::string marker = "PisteMarker/PisteMarker.oloassetspec";
            const std::string board = "ArrowBoard/ArrowBoard.oloassetspec";
            return { { marker, "PisteMarkerBlueBlank", Signs::MarkerFields(Blue) }, { marker, "PisteMarkerRedBlank", Signs::MarkerFields(Red) }, { marker, "PisteMarkerBlackBlank", Signs::MarkerFields(Black) }, { board, "ArrowBoardBlue", Signs::BoardFields(Blue) }, { board, "ArrowBoardRed", Signs::BoardFields(Red) }, { board, "ArrowBoardBlack", Signs::BoardFields(Black) }, { board, "ArrowBoardPlain", Signs::BoardFields(Plain) } };
        }
        std::filesystem::path PisteModels()
        {
            return ProjectDirectory() / "Assets/Models/Piste";
        }
    } // namespace

    TEST(KestrelSignModels, TheFieldsAreTheOnesTheModelsDeclare)
    {
        for (const SignModel& model : SignModels())
        {
            SCOPED_TRACE(model.Mesh);
            const auto spec = YAML::LoadFile((PisteModels() / model.Spec).string());
            YAML::Node fields;
            for (const auto& part : spec["AssetSpec"]["Parts"])
            {
                if (part["Mesh"].as<std::string>() == model.Mesh + ".gltf")
                    fields.reset(part["TextFields"]);
            }
            ASSERT_TRUE(fields && fields.IsSequence());
            ASSERT_EQ(fields.size(), model.Fields.size());
            for (sizet i = 0; i < fields.size(); ++i)
            {
                const auto& field = model.Fields[i];
                const auto vec3 = [&](const char* key)
                {
                    const auto value = fields[i][key].as<std::vector<f32>>();
                    return glm::vec3(value.at(0), value.at(1), value.at(2));
                };
                EXPECT_EQ(fields[i]["Name"].as<std::string>(), field.IsNumber ? "Number" : "Name");
                EXPECT_LT(glm::length(vec3("Position") - field.Position), 1e-4f);
                EXPECT_LT(glm::length(vec3("Normal") - field.Normal), 1e-4f);
                EXPECT_LT(glm::length(vec3("Right") - field.Right), 1e-4f);
                EXPECT_LT(glm::length(vec3("Ink") - field.Ink), 1e-4f);
                const auto size = fields[i]["Size"].as<std::vector<f32>>();
                EXPECT_LT(glm::length(glm::vec2(size.at(0), size.at(1)) - field.Size), 1e-4f);
            }
        }
    }

    TEST(KestrelSignModels, EachFieldIsCutOutOfItsPaintedFaceAndNothingElseIs)
    {
        for (const SignModel& model : SignModels())
        {
            SCOPED_TRACE(model.Mesh);
            const auto whole = ReadModel(PisteModels() / std::filesystem::path(model.Spec).parent_path() / (model.Mesh + ".gltf"));
            ASSERT_GT(whole.Indices.Num(), 0);
            const std::span<const Vertex> vertices(whole.Vertices.GetData(), static_cast<sizet>(whole.Vertices.Num()));
            const std::span<const u32> indices(whole.Indices.GetData(), static_cast<sizet>(whole.Indices.Num()));
            f64 fields = 0.0;
            for (const auto& field : model.Fields)
            {
                const auto uv = Signs::MapField(vertices, indices, field);
                ASSERT_TRUE(uv);
                for (const glm::vec2 corner : { glm::vec2(-0.5f), glm::vec2(0.5f) })
                {
                    const auto at = uv->At(corner * field.Size);
                    EXPECT_TRUE(at.x > 0.0f && at.y > 0.0f && at.x < 1.0f && at.y < 1.0f);
                }
                // About a texel for each millimetre, the same both ways.
                EXPECT_NEAR(glm::length(uv->PerRight) * 2048.0f, 1100.0f, 300.0f);
                EXPECT_NEAR(glm::length(uv->PerRight) / glm::length(uv->PerUp), 1.0f, 0.03f);
                fields += (field.Size.x - 0.004) * (field.Size.y - 0.004);
            }
            const auto open = Signs::CutFields(vertices, indices, model.Fields);
            EXPECT_NEAR(Area(whole) - Area(open), fields, 2e-4);
        }
    }

    TEST(KestrelSignModels, TheAtlasContinuesTheSheetAndPaintsOnlyInsideTheField)
    {
        // A sheet whose every texel is different from its neighbours.
        const auto picture = [](u32 size)
        {
            Signs::Picture out;
            out.Width = out.Height = size;
            out.Texels.SetNumZeroed(static_cast<i64>(size) * size * 4);
            for (i64 i = 0; i < static_cast<i64>(size) * size; ++i)
            {
                out.Texels[i * 4] = static_cast<u8>(i % 97);
                out.Texels[i * 4 + 1] = static_cast<u8>(100 + i / size % 89);
                out.Texels[i * 4 + 2] = static_cast<u8>((i * 7) % 61);
                out.Texels[i * 4 + 3] = 255;
            }
            return out;
        };
        Signs::Sheet sheet{ picture(1024), picture(1024), picture(512) };
        ASSERT_TRUE(sheet.IsValid());
        const auto& name = Signs::BoardFields(Signs::Style::Blue)[1];
        const auto& number = Signs::BoardFields(Signs::Style::Blue)[0];
        const Signs::FieldUv wide{ { 0.5f, 0.3f }, { 0.9f, 0.0f }, { 0.0f, -0.9f } };
        const Signs::FieldUv small{ { 0.2f, 0.7f }, { 0.9f, 0.0f }, { 0.0f, -0.9f } };
        const std::vector<Signs::Request> requests{ { wide, name, "Alm" }, { small, number, "3" }, { wide, name, "Alm" }, { wide, name, "Übergossene Alm" } };
        std::string reason;
        const auto atlas = Signs::PaintAtlas(sheet, requests, reason);
        ASSERT_TRUE(atlas) << reason;
        ASSERT_EQ(atlas->Tiles.Num(), 4);
        EXPECT_LT(glm::length(atlas->Tiles[0].Uv.Middle - atlas->Tiles[2].Uv.Middle), 1e-6f) << "one tile for one text";
        EXPECT_GT(glm::length(atlas->Tiles[0].Uv.Middle - atlas->Tiles[3].Uv.Middle), 1e-3f);
        for (sizet i = 0; i < requests.size(); ++i)
        {
            const auto& request = requests[i];
            const auto& tile = atlas->Tiles[static_cast<i32>(i)];
            const auto shift = tile.Uv.Middle * glm::vec2(atlas->Colour.Width, atlas->Colour.Height) - request.Uv.Middle * 1024.0f;
            EXPECT_NEAR(shift.x, std::round(shift.x / Signs::kTileGrid) * Signs::kTileGrid, 0.01f) << "the mips line up";
            EXPECT_NEAR(shift.y, std::round(shift.y / Signs::kTileGrid) * Signs::kTileGrid, 0.01f);
            u32 painted = 0;
            // From a margin outside the field to a margin outside it.
            const glm::vec2 half = 0.5f * request.Where.Size * 0.9f * 1024.0f;
            const glm::vec2 middle = request.Uv.Middle * 1024.0f;
            for (i32 y = static_cast<i32>(middle.y - half.y) - 6; y < static_cast<i32>(middle.y + half.y) + 6; ++y)
            {
                for (i32 x = static_cast<i32>(middle.x - half.x) - 6; x < static_cast<i32>(middle.x + half.x) + 6; ++x)
                {
                    const i64 from = (static_cast<i64>(y) * 1024 + x) * 4;
                    const i64 to = ((static_cast<i64>(y) + std::lround(shift.y)) * atlas->Colour.Width + x + std::lround(shift.x)) * 4;
                    const bool same = std::memcmp(&sheet.Colour.Texels[from], &atlas->Colour.Texels[to], 4) == 0;
                    painted += same ? 0 : 1;
                    if (static_cast<f32>(x) < middle.x - half.x - 1.0f || static_cast<f32>(x) > middle.x + half.x + 1.0f ||
                        static_cast<f32>(y) < middle.y - half.y - 1.0f || static_cast<f32>(y) > middle.y + half.y + 1.0f)
                    {
                        ASSERT_TRUE(same) << "ink beyond the field at " << x << ", " << y;
                    }
                }
            }
            EXPECT_GT(painted, 200u);
        }

        // More names than the largest atlas holds are refused with the reason, not cut off.
        std::vector<Signs::Request> many;
        for (u32 i = 0; i < 400; ++i)
            many.push_back({ wide, name, "Run " + std::to_string(i) });
        EXPECT_FALSE(Signs::PaintAtlas(sheet, many, reason));
        EXPECT_FALSE(reason.empty());
    }
} // namespace Kestrel::Tests
