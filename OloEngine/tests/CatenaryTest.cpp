// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Math/Catenary.h"

#include <cmath>
#include <tuple>
#include <limits>

// =============================================================================
// CatenaryTest: the rope-sag helper (OloEngine::Catenary) against the closed
// form a·cosh((x − x0) / a) + c, written out independently here, and against
// the catenary's own differential equation for an inclined span, where the
// vertex has no simple closed form to compare with.
// =============================================================================

namespace
{
    namespace Catenary = OloEngine::Catenary;

    // The textbook level span: vertex at mid-span, y(0) = 0.
    f64 LevelHeight(f64 horizontal, f64 parameter, f64 x)
    {
        const f64 vertex = horizontal * 0.5;
        return parameter * std::cosh((x - vertex) / parameter) - parameter * std::cosh(vertex / parameter);
    }

    TEST(CatenaryTest, LevelSpanMatchesTheClosedForm)
    {
        constexpr f64 kSpan = 100.0;
        constexpr f64 kParameter = 50.0;
        const auto span = Catenary::Solve(kSpan, 0.0, kParameter);
        ASSERT_TRUE(span.has_value());
        EXPECT_NEAR(span->Vertex, 50.0, 1.0e-12);
        for (f64 x = 0.0; x <= kSpan; x += 12.5)
            EXPECT_NEAR(Catenary::HeightAt(*span, x), LevelHeight(kSpan, kParameter, x), 1.0e-9) << "x = " << x;
        // a·(cosh(L / 2a) − 1) = 50·(cosh 1 − 1) and 2a·sinh(L / 2a) = 100·sinh 1.
        EXPECT_NEAR(Catenary::SagAt(*span, 50.0), 50.0 * (std::cosh(1.0) - 1.0), 1.0e-9);
        EXPECT_NEAR(Catenary::Length(*span), 100.0 * std::sinh(1.0), 1.0e-9);
        const auto low = Catenary::Lowest(*span);
        EXPECT_NEAR(low.X, 50.0, 1.0e-12);
        EXPECT_NEAR(low.Height, -50.0 * (std::cosh(1.0) - 1.0), 1.0e-9);
    }

    TEST(CatenaryTest, TautRopeSagsLikeTheParabola)
    {
        // a ≫ L: the naive a·(cosh(L / 2a) − 1) cancels to zero at a = 1e10; the
        // helper's sinh product keeps the sag, L² / 8a, to a relative 1e-6.
        const auto span = Catenary::Solve(100.0, 0.0, 1.0e10);
        ASSERT_TRUE(span.has_value());
        const f64 expected = 100.0 * 100.0 / (8.0 * 1.0e10);
        EXPECT_NEAR(Catenary::SagAt(*span, 50.0) / expected, 1.0, 1.0e-6);
    }

    TEST(CatenaryTest, InclinedSpanMeetsBothSupportsAndSolvesTheCatenaryEquation)
    {
        constexpr f64 kSpan = 180.0;
        constexpr f64 kRise = 70.0;
        constexpr f64 kParameter = 400.0;
        const auto span = Catenary::Solve(kSpan, kRise, kParameter);
        ASSERT_TRUE(span.has_value());
        EXPECT_NEAR(Catenary::HeightAt(*span, 0.0), 0.0, 1.0e-12);
        EXPECT_NEAR(Catenary::HeightAt(*span, kSpan), kRise, 1.0e-9);
        // y'' = sqrt(1 + y'²) / a, by central differences, along the span.
        constexpr f64 kH = 1.0e-2;
        for (f64 x = 10.0; x < kSpan; x += 20.0)
        {
            const f64 left = Catenary::HeightAt(*span, x - kH);
            const f64 middle = Catenary::HeightAt(*span, x);
            const f64 right = Catenary::HeightAt(*span, x + kH);
            const f64 slope = (right - left) / (2.0 * kH);
            const f64 curvature = (right - 2.0 * middle + left) / (kH * kH);
            EXPECT_NEAR(curvature, std::sqrt(1.0 + slope * slope) / kParameter, 1.0e-5) << "x = " << x;
            EXPECT_NEAR(Catenary::SlopeAt(*span, x), slope, 1.0e-6) << "x = " << x;
            EXPECT_GT(Catenary::SagAt(*span, x), 0.0) << "the rope hangs below its chord";
        }
        // The arc length by fine integration of sqrt(1 + y'²).
        f64 arc = 0.0;
        constexpr int kSteps = 20000;
        for (int i = 0; i < kSteps; ++i)
        {
            const f64 x = (static_cast<f64>(i) + 0.5) * kSpan / kSteps;
            const f64 slope = Catenary::SlopeAt(*span, x);
            arc += std::sqrt(1.0 + slope * slope) * kSpan / kSteps;
        }
        EXPECT_NEAR(Catenary::Length(*span), arc, 1.0e-6);
    }

    TEST(CatenaryTest, LowestPointIsASupportWhenTheRopeClimbsAllTheWay)
    {
        // Steep and taut: the vertex lies left of the span.
        const auto climbing = Catenary::Solve(100.0, 60.0, 500.0);
        ASSERT_TRUE(climbing.has_value());
        EXPECT_LT(climbing->Vertex, 0.0);
        EXPECT_EQ(Catenary::Lowest(*climbing).X, 0.0);
        // The same supports reversed: the lowest point is the right support.
        const auto falling = Catenary::Solve(100.0, -60.0, 500.0);
        ASSERT_TRUE(falling.has_value());
        EXPECT_GT(falling->Vertex, 100.0);
        EXPECT_NEAR(Catenary::Lowest(*falling).Height, -60.0, 1.0e-12);
        // Slack: the rope dips below the lower support between them.
        const auto slack = Catenary::Solve(100.0, 10.0, 30.0);
        ASSERT_TRUE(slack.has_value());
        const auto low = Catenary::Lowest(*slack);
        EXPECT_GT(low.X, 0.0);
        EXPECT_LT(low.X, 100.0);
        EXPECT_LT(low.Height, 0.0);
        EXPECT_NEAR(Catenary::SlopeAt(*slack, low.X), 0.0, 1.0e-12);
    }

    TEST(CatenaryTest, ParameterForADesignSagRoundTrips)
    {
        for (const f64 rise : { 0.0, 35.0, -80.0 })
        {
            const auto parameter = Catenary::ParameterForMidspanSag(150.0, rise, 4.0);
            ASSERT_TRUE(parameter.has_value()) << "rise " << rise;
            const auto span = Catenary::Solve(150.0, rise, *parameter);
            ASSERT_TRUE(span.has_value());
            EXPECT_NEAR(Catenary::SagAt(*span, 75.0), 4.0, 1.0e-9) << "rise " << rise;
        }
        EXPECT_FALSE(Catenary::ParameterForMidspanSag(150.0, 0.0, 0.0).has_value());
        // An inclined span sags more than a level one at the same parameter: the
        // search widens its taut end until it brackets the sag asked for.
        const auto steep = Catenary::ParameterForMidspanSag(100.0, 100'000.0, 1.0);
        ASSERT_TRUE(steep.has_value());
        EXPECT_NEAR(Catenary::SagAt(*Catenary::Solve(100.0, 100'000.0, *steep), 50.0), 1.0, 1.0e-6);
        EXPECT_FALSE(Catenary::ParameterForMidspanSag(0.0, 0.0, 4.0).has_value());
        EXPECT_FALSE(Catenary::ParameterForMidspanSag(150.0, 0.0, std::numeric_limits<f64>::quiet_NaN()).has_value());
        EXPECT_FALSE(Catenary::ParameterForMidspanSag(150.0, 0.0, std::numeric_limits<f64>::infinity()).has_value())
            << "no catenary sags without bound";
    }

    TEST(CatenaryTest, InvalidInputHasNoSpan)
    {
        constexpr f64 kNan = std::numeric_limits<f64>::quiet_NaN();
        EXPECT_FALSE(Catenary::Solve(0.0, 1.0, 100.0).has_value());
        EXPECT_FALSE(Catenary::Solve(-5.0, 1.0, 100.0).has_value());
        EXPECT_FALSE(Catenary::Solve(10.0, 1.0, 0.0).has_value());
        EXPECT_FALSE(Catenary::Solve(10.0, kNan, 100.0).has_value());
        EXPECT_FALSE(Catenary::Solve(10.0, 1.0, std::numeric_limits<f64>::infinity()).has_value());
        // So slack that cosh overflows f64.
        EXPECT_FALSE(Catenary::Solve(1.0e6, 0.0, 1.0).has_value());
    }

    TEST(CatenaryTest, ExtremeButRepresentableSpansStayFinite)
    {
        // A parameter near the f64 limit: the span is a straight line, never 2a.
        const auto taut = Catenary::Solve(1.0, 1.0, 1.0e308);
        ASSERT_TRUE(taut.has_value());
        EXPECT_NEAR(Catenary::HeightAt(*taut, 1.0), 1.0, 1.0e-12);
        EXPECT_NEAR(Catenary::Length(*taut), std::sqrt(2.0), 1.0e-12);
        // A very slack span whose length is near 1.4e217: the norm is scaled.
        const auto slack = Catenary::Solve(1000.0, 0.0, 1.0);
        ASSERT_TRUE(slack.has_value());
        EXPECT_TRUE(std::isfinite(Catenary::Length(*slack)));
        EXPECT_NEAR(Catenary::Length(*slack) / (2.0 * std::sinh(500.0)), 1.0, 1.0e-12);
        // A span whose rope is longer than f64 holds: infinity, not NaN.
        const auto endless = Catenary::Solve(1.0e308, 0.0, 2.5e307);
        ASSERT_TRUE(endless.has_value());
        EXPECT_TRUE(std::isinf(Catenary::Length(*endless)));
        // Its chord overflows too, but its rise is kept: the far support is 1e308 up.
        const auto steep = Catenary::Solve(1.0e308, 1.0e308, 2.5e307);
        ASSERT_TRUE(steep.has_value());
        EXPECT_NEAR(Catenary::HeightAt(*steep, 1.0e308) / 1.0e308, 1.0, 1.0e-9);
        // A tiny span with a huge rise: h / L overflows, h / D does not.
        const auto sheer = Catenary::Solve(1.0e-20, 1.0e300, 1.0e-22);
        ASSERT_TRUE(sheer.has_value());
        EXPECT_NEAR(Catenary::HeightAt(*sheer, 1.0e-20) / 1.0e300, 1.0, 1.0e-9);
        // Its mirror falling 1e287: the height product is ordered so it stays finite.
        const auto drop = Catenary::Solve(1.0e-20, -1.0e287, 1.0e-22);
        ASSERT_TRUE(drop.has_value());
        const f64 closeToStart = Catenary::HeightAt(*drop, 4.0e-22);
        EXPECT_TRUE(std::isfinite(closeToStart)) << closeToStart;
        EXPECT_LT(closeToStart, 0.0);
    }

    // A sag far smaller than the rise round-trips: the inverse reads the closed
    // form, not a difference of two heights. Level and ordinary spans agree with
    // the sag read off the rope.
    TEST(CatenaryTest, AShallowInclinedSagRoundTrips)
    {
        const auto parameter = Catenary::ParameterForMidspanSag(100.0, 100.0, 1.0e-16);
        ASSERT_TRUE(parameter.has_value());
        const auto span = Catenary::Solve(100.0, 100.0, *parameter);
        ASSERT_TRUE(span.has_value());
        EXPECT_NEAR(Catenary::MidspanSag(*span) / 1.0e-16, 1.0, 1.0e-9);
        // SagAt reads it too, and the parabola's proportions a quarter along.
        EXPECT_NEAR(Catenary::SagAt(*span, 50.0) / 1.0e-16, 1.0, 1.0e-9);
        EXPECT_NEAR(Catenary::SagAt(*span, 25.0) / 1.0e-16, 0.75, 1.0e-6);
        for (const auto& [horizontal, rise, parameterValue] : { std::tuple{ 200.0, 0.0, 900.0 }, std::tuple{ 200.0, 60.0, 900.0 } })
        {
            const auto ordinary = Catenary::Solve(horizontal, rise, parameterValue);
            ASSERT_TRUE(ordinary.has_value());
            EXPECT_NEAR(Catenary::MidspanSag(*ordinary), Catenary::SagAt(*ordinary, horizontal * 0.5), 1.0e-12);
            for (const f64 x : { 0.0, 10.0, horizontal * 0.25, horizontal * 0.9, horizontal })
                EXPECT_NEAR(Catenary::SagAt(*ordinary, x), rise * (x / horizontal) - Catenary::HeightAt(*ordinary, x), 1.0e-9) << x;
        }
    }

    // SagAt keeps its small terms where its arguments nearly meet and its large
    // factors where their product would overflow: next to the left support of a
    // steep span (80-digit reference 6.93846524077e-15), and next to the right
    // support of a span 1e308 long (2a·sinh((L − x) / 2a)·sinh(x / 2a)).
    TEST(CatenaryTest, SagAtKeepsSmallAndLargeTerms)
    {
        const auto steep = Catenary::Solve(100.0, 1'000.0, 50.0);
        ASSERT_TRUE(steep.has_value());
        EXPECT_NEAR(Catenary::SagAt(*steep, 1.0e-15) / 6.93846524077e-15, 1.0, 1.0e-9);
        const auto vast = Catenary::Solve(1.0e308, 0.0, 2.5e307);
        ASSERT_TRUE(vast.has_value());
        const f64 expected = 5.0e307 * std::sinh(0.002) * std::sinh(1.998);
        EXPECT_NEAR(Catenary::SagAt(*vast, 9.99e307) / expected, 1.0, 1.0e-9);
        EXPECT_DOUBLE_EQ(Catenary::SagAt(*vast, 1.0e308), 0.0);
    }

    // The right support is at the rise the span was solved for, even where the
    // vertex has rounded the small correction away.
    TEST(CatenaryTest, TheRightSupportIsAtTheRise)
    {
        const auto span = Catenary::Solve(100.0, 1.0, 0.1);
        ASSERT_TRUE(span.has_value());
        EXPECT_DOUBLE_EQ(Catenary::HeightAt(*span, 100.0), 1.0);
        EXPECT_DOUBLE_EQ(Catenary::SagAt(*span, 100.0), 0.0);
    }

    // The design-sag inverse reaches both ends of what Solve accepts: the
    // slackest span (half-span ratio 700) and a parameter near 1.25e302.
    TEST(CatenaryTest, ADesignSagAtTheEndsOfTheRangeIsFound)
    {
        const auto slackest = Catenary::Solve(1'400.0, 0.0, 1.0);
        ASSERT_TRUE(slackest.has_value());
        const auto back = Catenary::ParameterForMidspanSag(1'400.0, 0.0, Catenary::MidspanSag(*slackest));
        ASSERT_TRUE(back.has_value());
        EXPECT_NEAR(*back, 1.0, 1.0e-9);
        const auto taut = Catenary::ParameterForMidspanSag(1.0, 1.0e10, 1.0e-293);
        ASSERT_TRUE(taut.has_value());
        const auto span = Catenary::Solve(1.0, 1.0e10, *taut);
        ASSERT_TRUE(span.has_value());
        EXPECT_NEAR(Catenary::MidspanSag(*span) / 1.0e-293, 1.0, 1.0e-9);
    }

    // The design-sag inverse never squares the span or multiplies its bracket's
    // ends, so a representable parameter is found at the f64 extremes; L² / 8s
    // is the answer for a taut level span.
    TEST(CatenaryTest, ADesignSagAtTheExtremesIsFound)
    {
        const struct
        {
            f64 Horizontal;
            f64 Sag;
        } cases[] = { { 1.0e155, 1.0e154 }, { 1.0e100, 1.0e-70 } };
        for (const auto& c : cases)
        {
            const auto parameter = Catenary::ParameterForMidspanSag(c.Horizontal, 0.0, c.Sag);
            ASSERT_TRUE(parameter.has_value()) << c.Horizontal << " / " << c.Sag;
            const auto span = Catenary::Solve(c.Horizontal, 0.0, *parameter);
            ASSERT_TRUE(span.has_value());
            EXPECT_NEAR(Catenary::SagAt(*span, c.Horizontal * 0.5) / c.Sag, 1.0, 1.0e-9) << c.Horizontal;
        }
        const auto taut = Catenary::ParameterForMidspanSag(1.0e100, 0.0, 1.0e-70);
        ASSERT_TRUE(taut.has_value());
        EXPECT_NEAR(*taut / 1.25e269, 1.0, 1.0e-9);
    }
} // namespace
