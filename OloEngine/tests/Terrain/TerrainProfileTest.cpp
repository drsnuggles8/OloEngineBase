// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Terrain/TerrainProfile.h"

#include <array>
#include <cmath>
#include <limits>
#include <optional>

// =============================================================================
// TerrainProfileTest: the terrain-profile sampler over a synthetic ridge, a
// height function the test knows exactly: spacing, the exact end sample, the
// heights, interpolation, the steepest stretch and a missing height.
// =============================================================================

namespace
{
    namespace Profile = OloEngine::TerrainProfile;

    // A ridge across the z axis: 100 m of base, rising 30 m to a crest at
    // z = 200 over 50 m on either side (a 60 % slope).
    std::optional<f64> Ridge(glm::dvec2 point)
    {
        return 100.0 + 30.0 * std::max(0.0, 1.0 - std::abs(point.y - 200.0) / 50.0);
    }

    TEST(TerrainProfileTest, SamplesAStraightLineEvenlyToItsExactEnd)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 400.0) };
        const auto profile = Profile::SampleLine(line, 5.0, Ridge);
        ASSERT_TRUE(profile.has_value());
        ASSERT_TRUE(profile->IsComplete());
        ASSERT_EQ(profile->Samples.Num(), 81);
        for (i32 i = 0; i < profile->Samples.Num(); ++i)
        {
            const auto& sample = profile->Samples[i];
            EXPECT_NEAR(sample.Distance, 5.0 * i, 1.0e-9);
            EXPECT_NEAR(sample.Position.y, 5.0 * i, 1.0e-9);
            EXPECT_DOUBLE_EQ(sample.Height, *Ridge(sample.Position));
        }
        EXPECT_EQ(profile->Samples.Last().Position, line[1]) << "the end is sampled exactly, not accumulated";
        EXPECT_DOUBLE_EQ(profile->Samples[40].Height, 130.0) << "the crest";
    }

    TEST(TerrainProfileTest, SplitsEachSegmentAndKeepsEveryVertex)
    {
        // 30 m then 50 m with a 20 m step: 2 and 3 equal pieces.
        const std::array<glm::dvec2, 3> line{ glm::dvec2(0.0, 0.0), glm::dvec2(30.0, 0.0), glm::dvec2(30.0, 50.0) };
        const auto profile = Profile::SampleLine(line, 20.0, Ridge);
        ASSERT_TRUE(profile.has_value());
        ASSERT_EQ(profile->Samples.Num(), 6);
        EXPECT_NEAR(profile->Samples[1].Distance, 15.0, 1.0e-12);
        EXPECT_EQ(profile->Samples[2].Position, line[1]);
        EXPECT_NEAR(profile->Samples[2].Distance, 30.0, 1.0e-12);
        EXPECT_NEAR(profile->Samples[3].Distance, 30.0 + 50.0 / 3.0, 1.0e-12);
        EXPECT_NEAR(profile->Samples.Last().Distance, 80.0, 1.0e-12);
    }

    TEST(TerrainProfileTest, InterpolatesAndFindsTheSteepestStretch)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(10.0, 0.0), glm::dvec2(10.0, 400.0) };
        const auto profile = Profile::SampleLine(line, 2.0, Ridge);
        ASSERT_TRUE(profile.has_value());
        const std::span samples(profile->Samples.GetData(), static_cast<sizet>(profile->Samples.Num()));
        EXPECT_NEAR(Profile::HeightAt(samples, 175.0), 115.0, 1.0e-9);
        EXPECT_NEAR(Profile::HeightAt(samples, 201.0), 129.4, 1.0e-9);
        EXPECT_DOUBLE_EQ(Profile::HeightAt(samples, -5.0), 100.0) << "clamped to the first sample";
        const auto steepest = Profile::SteepestGradient(samples, 10.0);
        EXPECT_NEAR(steepest.Gradient, 0.6, 1.0e-9);
        EXPECT_GE(steepest.Distance, 150.0);
        EXPECT_LE(steepest.Distance, 240.0);
        // A baseline across the crest averages rise and fall: never steeper than a flank.
        EXPECT_LE(Profile::SteepestGradient(samples, 100.0).Gradient, 0.6 + 1.0e-12);
    }

    TEST(TerrainProfileTest, ReportsWhereTheGroundRunsOut)
    {
        const auto edge = [](glm::dvec2 point) -> std::optional<f64>
        {
            return point.y > 300.0 ? std::nullopt : Ridge(point);
        };
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 400.0) };
        const auto profile = Profile::SampleLine(line, 4.0, edge);
        ASSERT_TRUE(profile.has_value());
        EXPECT_FALSE(profile->IsComplete());
        EXPECT_NEAR(*profile->MissingAt, 304.0, 1.0e-9);
        EXPECT_EQ(profile->Samples.Num(), 76) << "the samples before it are kept";
    }

    TEST(TerrainProfileTest, RefusesInvalidInput)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 400.0) };
        const std::array<glm::dvec2, 1> point{ glm::dvec2(0.0, 0.0) };
        EXPECT_FALSE(Profile::SampleLine(point, 5.0, Ridge).has_value());
        EXPECT_FALSE(Profile::SampleLine(line, 0.0, Ridge).has_value());
        EXPECT_FALSE(Profile::SampleLine(line, 5.0, {}).has_value());
        EXPECT_FALSE(Profile::SampleLine(line, 5.0, Ridge, 80).has_value()) << "81 samples needed";
        const std::array<glm::dvec2, 2> infinite{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, std::numeric_limits<f64>::infinity()) };
        EXPECT_FALSE(Profile::SampleLine(infinite, 5.0, Ridge).has_value());
    }
} // namespace
