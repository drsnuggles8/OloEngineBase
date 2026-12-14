// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Terrain/TerrainProfile.h"

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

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

    TEST(TerrainProfileTest, AddsTheExtraDistancesAsSamples)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 20.0) };
        const std::array<f64, 5> extra{ 3.0, 7.25, 10.0, -1.0, 25.0 }; // 10 is a regular sample; -1 and 25 lie off the line
        const auto profile = Profile::SampleLine(line, 5.0, Ridge, 1u << 20, extra);
        ASSERT_TRUE(profile.has_value());
        ASSERT_EQ(profile->Samples.Num(), 7) << "0, 3, 5, 7.25, 10, 15, 20";
        EXPECT_NEAR(profile->Samples[1].Distance, 3.0, 1.0e-12);
        EXPECT_NEAR(profile->Samples[1].Position.y, 3.0, 1.0e-12);
        EXPECT_NEAR(profile->Samples[3].Distance, 7.25, 1.0e-12);
        for (i32 i = 1; i < profile->Samples.Num(); ++i)
            EXPECT_GT(profile->Samples[i].Distance, profile->Samples[i - 1].Distance);
    }

    TEST(TerrainProfileTest, ExtrasNeverDisplaceTheLinesOwnSamples)
    {
        // An extra a hair before the end is dropped, not the end: the end's
        // missing ground is still found.
        const auto beforeEnd = [](glm::dvec2 point) -> std::optional<f64>
        { return point.y > 19.99999999 ? std::nullopt : Ridge(point); };
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 20.0) };
        const std::array<f64, 1> nearEnd{ 19.9999995 };
        const auto profile = Profile::SampleLine(line, 5.0, beforeEnd, 1u << 20, nearEnd);
        ASSERT_TRUE(profile.has_value());
        EXPECT_FALSE(profile->IsComplete()) << "the end was sampled and its ground is missing";
        ASSERT_TRUE(profile->MissingAt.has_value());
        EXPECT_NEAR(*profile->MissingAt, 20.0, 1.0e-12);
        // Only the extras kept count against the limit: a duplicate and two off the
        // line leave the five regular samples within a limit of five.
        const std::array<f64, 3> ignored{ 10.0, -1.0, 25.0 };
        const auto limited = Profile::SampleLine(line, 5.0, Ridge, 5, ignored);
        ASSERT_TRUE(limited.has_value());
        EXPECT_EQ(limited->Samples.Num(), 5);
    }

    // Every vertex is a sample, however close to the one before: an end a hair
    // past a vertex is still read (and its missing ground found). A repeated
    // vertex adds no sample and is not charged against the limit.
    TEST(TerrainProfileTest, KeepsCloseVerticesAndSkipsRepeatedOnes)
    {
        const auto beforeEnd = [](glm::dvec2 point) -> std::optional<f64>
        { return point.y > 19.99999999 ? std::nullopt : Ridge(point); };
        const std::array<glm::dvec2, 3> close{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 19.9999995), glm::dvec2(0.0, 20.0) };
        const auto profile = Profile::SampleLine(close, 5.0, beforeEnd);
        ASSERT_TRUE(profile.has_value());
        EXPECT_FALSE(profile->IsComplete());
        ASSERT_TRUE(profile->MissingAt.has_value());
        EXPECT_NEAR(*profile->MissingAt, 20.0, 1.0e-12);
        const std::array<glm::dvec2, 3> repeated{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 0.0), glm::dvec2(5.0, 0.0) };
        const auto two = Profile::SampleLine(repeated, 5.0, Ridge, 2);
        ASSERT_TRUE(two.has_value());
        EXPECT_EQ(two->Samples.Num(), 2);
    }

    // A point whose distance along the line cannot be told from the one before
    // refuses the line rather than being dropped.
    TEST(TerrainProfileTest, RefusesAPointItCannotPlace)
    {
        const std::array<glm::dvec2, 3> distant{ glm::dvec2(0.0, 0.0), glm::dvec2(1.0e16, 0.0), glm::dvec2(1.0e16, 1.0) };
        EXPECT_FALSE(Profile::SampleLine(distant, 1.0e16, Ridge).has_value());
    }

    // Extras within a micrometre band are one sample whatever their order: the
    // same set refuses (four samples over a limit of three) in either order.
    TEST(TerrainProfileTest, ExtrasDoNotDependOnTheirOrder)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 20.0) };
        std::vector<f64> late(7, 7.00000075);
        late.push_back(7.0000015);
        late.push_back(7.0);
        std::vector<f64> early{ 7.0 };
        early.insert(early.end(), 7, 7.00000075);
        early.push_back(7.0000015);
        EXPECT_FALSE(Profile::SampleLine(line, 20.0, Ridge, 3, late).has_value());
        EXPECT_FALSE(Profile::SampleLine(line, 20.0, Ridge, 3, early).has_value());
        const auto room = Profile::SampleLine(line, 20.0, Ridge, 4, late);
        ASSERT_TRUE(room.has_value());
        EXPECT_EQ(room->Samples.Num(), 4);
    }

    // Many copies of one extra distance are gathered within twice the limit
    // (compacted as they come), not refused and not held all at once.
    TEST(TerrainProfileTest, ManyDuplicateExtrasStayWithinTheLimit)
    {
        const std::array<glm::dvec2, 2> line{ glm::dvec2(0.0, 0.0), glm::dvec2(0.0, 20.0) };
        std::vector<f64> copies(10'000, 7.0);
        const auto profile = Profile::SampleLine(line, 5.0, Ridge, 6, copies);
        ASSERT_TRUE(profile.has_value());
        EXPECT_EQ(profile->Samples.Num(), 6);
    }

    // Heights far apart divide by the run before they are subtracted.
    TEST(TerrainProfileTest, TheGradientOfExtremeHeightsIsFinite)
    {
        std::array<Profile::Sample, 2> samples{};
        samples[0] = { 0.0, glm::dvec2(0.0), -1.0e308 };
        samples[1] = { 10.0, glm::dvec2(0.0, 10.0), 1.0e308 };
        const auto steepest = Profile::SteepestGradient(samples, 5.0);
        EXPECT_NEAR(steepest.Gradient / 2.0e307, 1.0, 1.0e-12);
    }

    TEST(TerrainProfileTest, FindsAPairLongerThanTheFirstOverTheBaseline)
    {
        // 0.399 per metre plus 0, +2.5, 0, -2.5 cm at each 2.5 m sample: the pair
        // 0 m to 12.5 m climbs 40.1 %, steeper than any pair just over 10 m.
        Profile::Profile profile;
        constexpr std::array<f64, 4> kOffsets{ 0.0, 0.025, 0.0, -0.025 };
        for (i32 i = 0; i <= 8; ++i)
        {
            const f64 distance = 2.5 * i;
            profile.Samples.Add({ distance, glm::dvec2(0.0, distance), 0.399 * distance + kOffsets[static_cast<sizet>(i % 4)] });
        }
        const std::span samples(profile.Samples.GetData(), static_cast<sizet>(profile.Samples.Num()));
        EXPECT_NEAR(Profile::SteepestGradient(samples, 10.0).Gradient, (0.399 * 12.5 + 0.025) / 12.5, 1.0e-12);
    }

    TEST(TerrainProfileTest, InterpolatesSafely)
    {
        Profile::Profile profile;
        profile.Samples.Add({ 0.0, glm::dvec2(0.0), -1.0e308 });
        profile.Samples.Add({ 2.0, glm::dvec2(0.0, 2.0), 1.0e308 });
        const std::span samples(profile.Samples.GetData(), 2);
        EXPECT_NEAR(Profile::HeightAt(samples, 1.0), 0.0, 1.0e292) << "finite at the midpoint of two huge heights";
        EXPECT_TRUE(std::isfinite(Profile::HeightAt(samples, 1.0)));
        EXPECT_TRUE(std::isnan(Profile::HeightAt(samples, std::numeric_limits<f64>::quiet_NaN())));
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
        ASSERT_TRUE(profile->MissingAt.has_value());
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
