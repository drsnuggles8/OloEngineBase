// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/DDGI/DDGICommon.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/Instancing/LinkedInstancePackets.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_set>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr f32 kPositionError = 2e-5f;
        const std::array<glm::dvec3, 2> kLevel{ glm::dvec3(0, 5, 0), glm::dvec3(0, 5, 100) };
        // A rope tow: level to the guide wheels, and the return carried high on its posts.
        const std::array<glm::dvec3, 6> kTow{ glm::dvec3(10, 2, 20), glm::dvec3(10, 2, 21.35), glm::dvec3(10, 2, 30),
                                              glm::dvec3(10, 2, 110), glm::dvec3(10, 2, 118.65), glm::dvec3(10, 2, 120) };
        constexpr std::array<f64, 6> kTowRise{ 0.0, 0.0, 1.25, 1.25, 0.0, 0.0 };

        void CheckFrame(const glm::mat4& actual, const glm::mat4& expected)
        {
            for (i32 i = 0; i < 4; ++i)
                EXPECT_LT(glm::distance(actual[i], expected[i]), kPositionError) << "column " << i;
        }
    } // namespace

    TEST(RopePlacement, BakedCornersExpandAboutTheSameContactOnBothStrandsAndTurns)
    {
        constexpr f32 width = 0.075f;
        const auto path = RopePath::Build(kTow, 1.8, kTowRise);
        const auto chords = path.Strands(width, glm::vec4(1));
        ASSERT_GT(chords.Num(), 2);
        const glm::vec3 anchor(path.Points()[0].Position);
        for (const auto& chord : chords)
        {
            for (const f32 x : { -0.5f, 0.5f })
                for (const f32 y : { -0.5f, 0.5f })
                    for (const f32 z : { -0.5f, 0.5f })
                    {
                        const Vertex corner{ { x, y, z }, { 1, 0, 0 }, {} };
                        const auto baked = BakeStrandVertex(chord, anchor, corner);
                        const auto radial = DDGI::OctDecode(baked.TexCoord);
                        const glm::vec3 centre(chord.Transform * glm::vec4(0, 0, z, 1));
                        EXPECT_LT(glm::distance(baked.Position + anchor - radial * (width / std::sqrt(2.0f)), centre), kPositionError);
                        EXPECT_NEAR(glm::dot(radial, glm::normalize(glm::vec3(chord.Transform[2]))), 0.0f, 1e-5f);
                    }
        }
    }

    TEST(RopePlacement, InvalidSamplesAndPitchDoNotPublishInstances)
    {
        const f64 nan = std::numeric_limits<f64>::quiet_NaN();
        const f64 inf = std::numeric_limits<f64>::infinity();
        const auto valid = RopePath::Build(kLevel, 4.0);
        for (const f64 invalid : { 0.0, -1.0, nan, inf })
        {
            EXPECT_TRUE(RopePath::Build(kLevel, invalid).Points().IsEmpty());
            EXPECT_EQ(CarrierInstances(valid, invalid).Count(), 0);
        }
        EXPECT_TRUE(RopePath::Build({}, 4.0).Points().IsEmpty());
        EXPECT_TRUE(RopePath::Build(kLevel, 4.0, std::array{ 0.0, nan }).Points().IsEmpty());
        EXPECT_TRUE(RopePath::Build(kLevel, 4.0, std::array{ 0.0 }).Points().IsEmpty()) << "one for each sample";
        EXPECT_TRUE(RopePath::Build(kLevel, 4.0, std::array{ 0.0, 1.25 }).Points().IsEmpty()) << "a wheel lies level";
        EXPECT_TRUE(valid.Strands(-0.1f, glm::vec4(1)).IsEmpty());
        CheckFrame(valid.Grip(inf), glm::mat4(1));
        CheckFrame(valid.Grip(1.0, std::numeric_limits<f32>::quiet_NaN()), glm::mat4(1));
        auto broken = kLevel;
        broken[1].y = inf;
        EXPECT_TRUE(RopePath::Build(broken, 4.0).Points().IsEmpty());
        broken[1] = broken[0];
        const auto empty = RopePath::Build(broken, 4.0);
        EXPECT_TRUE(empty.Strands(0.1f, glm::vec4(1)).IsEmpty());
        EXPECT_EQ(CarrierInstances(empty, 10.0).Count(), 0);
        const std::array<glm::dvec3, 3> reversed{ kLevel[0], kLevel[1], glm::dvec3(0, 5, 50) };
        EXPECT_TRUE(RopePath::Build(reversed, 4.0).Points().IsEmpty());
    }

    TEST(RopePlacement, SagAndSteepGradesUseChordDistanceButCarriersHangVertical)
    {
        // XZ heading (3,4)/5, so the positive side is (4,-3)/5. The first
        // sample is below both supports and the second span climbs 12 in 5.
        const std::array<glm::dvec3, 3> centres{ glm::dvec3(10, 10, 20), glm::dvec3(13, 7, 24), glm::dvec3(16, 19, 28) };
        const auto path = RopePath::Build(centres, 4.0, std::array{ 0.0, 1.25, 0.0 });
        const f64 sag = std::sqrt(34.0);
        ASSERT_NEAR(path.Outgoing(), sag + 13.0, 1e-8);
        const auto support = path.Grip(sag);
        EXPECT_LT(glm::distance(glm::vec3(support[3]), glm::vec3(14.6f, 7, 22.8f)), kPositionError);
        EXPECT_LT(glm::distance(glm::vec3(support[2]), glm::vec3(0.6f, 0, 0.8f)), kPositionError);
        const auto up = path.Grip(sag + 6.5);
        EXPECT_LT(glm::distance(glm::vec3(up[3]), glm::vec3(16.1f, 13, 24.8f)), kPositionError);
        EXPECT_LT(glm::distance(glm::vec3(up[1]), glm::vec3(0, 1, 0)), kPositionError);
        // The return starts level with the wheel and climbs to its place on the support.
        const f64 upper = std::hypot(5.0, 10.75);
        const auto down = path.Grip(path.ReturnFrom() + 0.5 * upper);
        EXPECT_LT(glm::distance(glm::vec3(down[3]), glm::vec3(12.9f, 13.625f, 27.2f)), kPositionError);
        const auto raised = path.Grip(path.ReturnFrom() + upper);
        EXPECT_LT(glm::distance(glm::vec3(raised[3]), glm::vec3(11.4f, 8.25f, 25.2f)), kPositionError);
        EXPECT_LT(glm::length(support[2] + raised[2]), kPositionError);
    }

    TEST(RopePlacement, ARaisedReturnClimbsFromTheGuideWheelsAndBothWheelsLieLevel)
    {
        constexpr f64 radius = 0.9;
        const auto path = RopePath::Build(kTow, 2.0 * radius, kTowRise);
        ASSERT_GT(path.Length(), 200.0);
        i32 turns = 0, returning = 0;
        for (const auto& point : path.Points())
        {
            const auto& at = point.Position;
            if (at.z > 120.0 + 1e-6 || at.z < 20.0 - 1e-6)
            {
                EXPECT_NEAR(at.y, 2.0, 1e-11);
                EXPECT_NEAR(glm::length(glm::dvec2(at.x - 10.0, at.z - (at.z > 100.0 ? 120.0 : 20.0))), radius, 1e-11);
                ++turns;
            }
            else if (at.x < 10.0)
            {
                const auto sample = std::ranges::find_if(kTow, [&](const glm::dvec3& centre)
                                                         { return std::abs(centre.z - at.z) < 1e-9; });
                ASSERT_NE(sample, kTow.end());
                EXPECT_NEAR(at.y, 2.0 + kTowRise[static_cast<sizet>(sample - kTow.begin())], 1e-11);
                EXPECT_GE(point.Arc, path.ReturnFrom() - 1e-11);
                EXPECT_LE(point.Arc, path.ReturnTo() + 1e-11);
                ++returning;
            }
            else
                EXPECT_NEAR(at.y, 2.0, 1e-11);
        }
        EXPECT_EQ(turns, 2 * 23);
        EXPECT_EQ(returning, 6);
        const f64 back = 80.0 + 2.0 * (1.35 + std::hypot(8.65, 1.25));
        EXPECT_NEAR(path.ReturnTo() - path.ReturnFrom(), back, 1e-9);
        EXPECT_NEAR(path.Length(), 100.0 + back + 2.0 * 24.0 * 2.0 * radius * std::sin(std::numbers::pi / 48.0), 1e-9);

        // Carriers keep their pitch on both runs though one is longer, and hang facing
        // the way they go all along each.
        constexpr f64 pitch = 15.0;
        const CarrierInstances grips(path, pitch);
        ASSERT_GT(grips.Count(), 10);
        u32 up = 0, down = 0;
        for (i32 id = 0; id < grips.Count(); ++id)
        {
            const f64 a = grips.Arc(id, 4.0);
            const f64 b = grips.Arc((id + 1) % grips.Count(), 4.0);
            const bool outgoing = a < path.Outgoing() && b < path.Outgoing() && b > a;
            const bool coming = a > path.ReturnFrom() && b > a && b < path.ReturnTo();
            if (outgoing || coming)
                EXPECT_NEAR(b - a, pitch, 1e-9);
            up += outgoing;
            down += coming;
            if (coming)
                EXPECT_LT(glm::distance(glm::vec3(path.Grip(a)[2]), glm::vec3(0, 0, -1)), kPositionError);
        }
        EXPECT_GT(up, 3u);
        EXPECT_GT(down, 3u);
        const f64 lap = grips.Count() * pitch;
        for (f64 travel = 0.0; travel < lap; travel += 0.05)
            ASSERT_LT(glm::distance(glm::vec3(path.Grip(grips.Arc(0, travel))[3]), glm::vec3(path.Grip(grips.Arc(0, travel + 0.05))[3])), 0.0502f) << travel;
    }

    TEST(RopePlacement, ChordsJoinAtBothEndsAndFollowStationRadii)
    {
        const auto path = RopePath::Build(kLevel, 4.0);
        const auto& points = path.Points();
        const auto strands = path.Strands(0.08f, glm::vec4(1));
        ASSERT_GT(points.Num(), 4);
        ASSERT_EQ(strands.Num(), points.Num() - 1);
        EXPECT_LT(glm::distance(points[0].Position, points.Last().Position), 1e-8);
        // Two 100 m runs plus two polygonal half circles of radius 2.
        EXPECT_NEAR(path.Length(), 200.0 + 4.0 * std::numbers::pi, 0.1);
        std::unordered_set<u64> ids;
        for (i32 i = 0; i < strands.Num(); ++i)
        {
            const auto& strand = strands[i];
            const auto& a = points[i];
            const auto& b = points[i + 1];
            EXPECT_GT(b.Arc, a.Arc);
            EXPECT_NEAR(b.Arc - a.Arc, glm::distance(b.Position, a.Position), 1e-9);
            const glm::dvec3 axis(0, 5, std::clamp(a.Position.z, 0.0, 100.0));
            EXPECT_NEAR(glm::distance(a.Position, axis), 2.0, 1e-8);
            const auto& matrix = strand.Transform;
            EXPECT_LT(glm::distance(glm::vec3(matrix[3] - 0.5f * matrix[2]), glm::vec3(a.Position)), kPositionError);
            EXPECT_LT(glm::distance(glm::vec3(matrix[3] + 0.5f * matrix[2]), glm::vec3(b.Position)), kPositionError);
            EXPECT_NEAR(glm::length(matrix[0]), 0.08f, 1e-6f);
            EXPECT_GT(strand.StableID, 0u);
            EXPECT_TRUE(ids.insert(strand.StableID).second);
        }
        CheckFrame(path.Grip(-1.25), path.Grip(path.Length() - 1.25));
        CheckFrame(path.Grip(0.0), path.Grip(path.Length()));
        EXPECT_LE(glm::distance(path.Grip(-0.001)[3], path.Grip(0.001)[3]), 0.00201f);
        EXPECT_LT(glm::distance(path.Grip(-0.001)[2], path.Grip(0.001)[2]), 0.002f);
    }

    TEST(RopePlacement, FractionalPitchIsAbsorbedOnlyOnTurns)
    {
        const auto path = RopePath::Build(kLevel, 4.0);
        constexpr f64 pitch = 18.0;
        const CarrierInstances grips(path, pitch);
        // 212.56 m of rope means 12 carriers and 216 m of drive travel per lap.
        ASSERT_EQ(grips.Count(), 12);
        const f64 lap = grips.Count() * pitch;
        EXPECT_NEAR(grips.Arc(0, 0.0), 0.0, 1e-9);
        for (const f64 start : { 0.0, 0.5 * lap })
        {
            const f64 base = start > 0.0 ? 0.5 * path.Length() : 0.0;
            for (i32 i = 0; i < 5; ++i)
            {
                // 2.2 m/s over half a second on either straight run.
                const f64 travel = start + i * pitch;
                EXPECT_NEAR(grips.Arc(0, travel + 1.1), base + i * pitch + 1.1, 1e-8);
            }
        }
        for (i32 id = 0; id < grips.Count(); ++id)
        {
            const f64 arc = grips.Arc(id, 3.0);
            EXPECT_NEAR(grips.Arc(id, 3.0 - 20 * lap), arc, 1e-8);
            EXPECT_NEAR(grips.Arc(id, 3.0 + 99 * lap), arc, 1e-8);
            for (i32 other = 0; other < id; ++other)
                EXPECT_GT(std::abs(grips.Arc(other, 3.0) - arc), 1e-6);
        }
        const auto before = path.Grip(grips.Arc(0, lap - 0.001));
        const auto after = path.Grip(grips.Arc(0, lap + 0.001));
        EXPECT_LT(glm::distance(before[3], after[3]), 0.00201f);
    }

    TEST(RopePlacement, SwingPivotsAtContactAndHistorySharesTheRebasedOrigin)
    {
        const auto path = RopePath::Build(kLevel, 4.0);
        constexpr f32 roll = 0.1f;
        const auto still = path.Grip(30.0);
        const auto tilted = path.Grip(30.0, roll);
        EXPECT_LT(glm::distance(still[3], tilted[3]), kPositionError);
        EXPECT_LT(glm::distance(still[2], tilted[2]), kPositionError);
        EXPECT_NEAR(glm::dot(still[1], tilted[1]), std::cos(roll), 1e-6f);
        const auto first = MakeRopeInstance(7, tilted, glm::vec4(1));
        GPUScene scene;
        const GPUSceneGeometryKey geometry{ .m_VertexBuffer = 101, .m_IndexBuffer = 202 };
        const GPUSceneInstanceKey key{ .m_EntityId = 42, .m_Geometry = geometry, .m_InstanceId = first.StableID };
        const auto commit = [&](const InstanceData& member, glm::vec3 origin)
        {
            scene.BeginExtraction(1, origin);
            scene.ExtractGeometry(geometry, GPUSceneGeometryInput{ .m_VertexBuffer = RHI::ResourceHandle{ 1, 1 },
                                                                   .m_IndexBuffer = RHI::ResourceHandle{ 2, 1 },
                                                                   .m_IndexCount = 36,
                                                                   .m_VertexCount = 24 });
            scene.ExtractInstance(key, GPUSceneInstanceInput{ .m_WorldTransform = member.Transform });
            (void)scene.EndExtraction();
            return scene.GetInstanceRecord(scene.FindInstance(key));
        };
        const auto* initial = commit(first, glm::vec3(0));
        ASSERT_NE(initial, nullptr);
        CheckFrame(DecodeGPUSceneTransform(initial->PreviousTransform), tilted);

        const glm::vec4 shift(50, -25, -100, 0);
        auto rebased = path.Grip(32.0, roll);
        rebased[3] += shift;
        const auto next = MakeRopeInstance(7, rebased, glm::vec4(1));
        ASSERT_EQ(next.StableID, key.m_InstanceId);
        const glm::vec3 cameraOrigin(16, 8, 32);
        scene.ShiftOrigin(glm::vec3(shift));
        const auto* moved = commit(next, cameraOrigin);
        ASSERT_NE(moved, nullptr);
        const auto current = DecodeGPUSceneTransform(moved->CurrentTransform);
        const auto previous = DecodeGPUSceneTransform(moved->PreviousTransform);
        EXPECT_LT(glm::distance(previous[3], tilted[3] + shift - glm::vec4(cameraOrigin, 0)), kPositionError);
        EXPECT_LT(glm::distance(current[3] - previous[3], glm::vec4(0, 0, 2, 0)), kPositionError);
        const auto* held = commit(next, cameraOrigin);
        ASSERT_NE(held, nullptr);
        CheckFrame(DecodeGPUSceneTransform(held->PreviousTransform), current);
    }

    TEST(RopePlacement, LinkedPacketsKeepTheTailAndItsHistory)
    {
        constexpr u32 limit = CommandBucketConfig::kMaxDispatchableMeshInstances;
        TArray<InstanceData> members;
        TArray<u32> links;
        members.SetNum(limit + 1);
        links.SetNum(limit + 1);
        for (u32 i = 0; i <= limit; ++i)
        {
            members[i].Transform[3].x = static_cast<f32>(i);
            links[i] = limit - i;
        }
        u32 packets = 0;
        u32 seen = 0;
        const auto check = [&](auto batch, auto refs)
        {
            ASSERT_EQ(batch.size(), packets == 0 ? limit : 1u);
            ASSERT_EQ(refs.size(), batch.size());
            ++packets;
            for (sizet i = 0; i < batch.size(); ++i, ++seen)
            {
                EXPECT_FLOAT_EQ(batch[i].Transform[3].x, static_cast<f32>(seen));
                EXPECT_EQ(refs[i], limit - seen);
            }
        };
        EXPECT_FALSE(ForEachLinkedInstancePacket({ members.GetData(), limit + 1 }, { links.GetData(), limit }, check));
        EXPECT_EQ(packets, 0u);
        ASSERT_TRUE(ForEachLinkedInstancePacket({ members.GetData(), limit + 1 }, { links.GetData(), limit + 1 }, check));
        EXPECT_EQ(packets, 2u);
        EXPECT_EQ(seen, limit + 1);
    }

    TEST(RopePlacement, DispatchShiftsOnlyUnlinkedPosesAndCountsRejectedLinks)
    {
        const glm::vec3 origin(100, 8, -200);
        const auto path = RopePath::Build(kLevel, 4.0);
        const auto current = path.Grip(32.0);
        const auto previous = path.Grip(30.0);
        auto relative = current;
        relative[3] -= glm::vec4(origin, 0);
        InstanceData instance;
        GPUSceneDrawLink link{};
        link.m_Resolved = true;
        link.m_Instance = { 3, 1 };
        link.m_Material = { 4, 2 };
        link.m_CurrentTransform = current;
        link.m_PreviousTransform = previous;
        EXPECT_EQ(ApplyInstanceMotion(instance, previous, previous, origin, true, &link), InstanceMotionSource::Linked);
        CheckFrame(instance.Transform, current);
        CheckFrame(instance.PrevTransform, previous);
        EXPECT_TRUE(Math::BitwiseEqual(instance.GPUSceneRef, link.Ref()));

        link.m_Resolved = false;
        EXPECT_EQ(ApplyInstanceMotion(instance, current, current, origin, true, &link), InstanceMotionSource::Fallback);
        CheckFrame(instance.Transform, relative);
        CheckFrame(instance.PrevTransform, relative);
        EXPECT_EQ(instance.GPUSceneRef.w, GPUSceneDrawRefUnlinked);
        EXPECT_EQ(ApplyInstanceMotion(instance, current, current, origin, true, nullptr),
                  InstanceMotionSource::Fallback);
        CheckFrame(instance.PrevTransform, relative);
        EXPECT_EQ(ApplyInstanceMotion(instance, current, previous, origin, false, nullptr), InstanceMotionSource::Unlinked);
        CheckFrame(instance.Transform, relative);
        EXPECT_LT(glm::distance(instance.PrevTransform[3], previous[3] - glm::vec4(origin, 0)), kPositionError);
    }
} // namespace OloEngine::Tests
