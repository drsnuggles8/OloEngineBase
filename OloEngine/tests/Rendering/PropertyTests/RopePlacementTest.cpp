// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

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

        void CheckFrame(const glm::mat4& actual, const glm::mat4& expected)
        {
            for (i32 i = 0; i < 4; ++i)
                EXPECT_LT(glm::distance(actual[i], expected[i]), kPositionError) << "column " << i;
        }
    } // namespace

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
        EXPECT_TRUE(RopePath::Build(kLevel, 4.0, nan).Points().IsEmpty());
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
        const auto path = RopePath::Build(centres, 4.0, 1.25);
        const f64 sag = std::sqrt(34.0);
        ASSERT_NEAR(path.Outgoing(), sag + 13.0, 1e-8);
        const auto support = path.Grip(sag);
        EXPECT_LT(glm::distance(glm::vec3(support[3]), glm::vec3(14.6f, 7, 22.8f)), kPositionError);
        EXPECT_LT(glm::distance(glm::vec3(support[2]), glm::vec3(0.6f, 0, 0.8f)), kPositionError);
        const auto up = path.Grip(sag + 6.5);
        EXPECT_LT(glm::distance(glm::vec3(up[3]), glm::vec3(16.1f, 13, 24.8f)), kPositionError);
        EXPECT_LT(glm::distance(glm::vec3(up[1]), glm::vec3(0, 1, 0)), kPositionError);
        // The opposite half starts at the top, raised by the pulley offset.
        const auto down = path.Grip(path.Length() * 0.5 + 6.5);
        EXPECT_LT(glm::distance(glm::vec3(down[3]), glm::vec3(12.9f, 14.25f, 27.2f)), kPositionError);
        EXPECT_LT(glm::length(support[2] + path.Grip(path.Length() * 0.5 + 13.0)[2]), kPositionError);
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
        CheckFrame(first.PrevTransform, tilted);

        const glm::vec4 shift(50, -25, -100, 0);
        auto previous = first.Transform;
        previous[3] += shift;
        auto current = path.Grip(32.0, roll);
        current[3] += shift;
        const auto next = MakeRopeInstance(7, current, glm::vec4(1), &previous);
        EXPECT_EQ(next.StableID, 7u);
        CheckFrame(next.Transform, current);
        CheckFrame(next.PrevTransform, previous);
        EXPECT_LT(glm::distance(next.Transform[3] - next.PrevTransform[3], glm::vec4(0, 0, 2, 0)), kPositionError);
    }
} // namespace OloEngine::Tests
