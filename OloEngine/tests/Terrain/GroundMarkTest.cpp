// OLO_TEST_LAYER: L1
//
// The CPU half of the ground marks (GroundMark.h): what a band's image holds at a place on the
// ground, that the pieces of one line and the arms of a junction paint every place once, and the
// limits. The rendered half is GroundMarkEvidenceTest.
#include "OloEnginePCH.h"

#include "OloEngine/Terrain/GroundMark.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        using Line = std::vector<GroundBandPoint>;

        struct Texel
        {
            f32 R = 0.0f, G = 0.0f, B = 0.0f, A = 0.0f;
        };

        // The texel over a place on the ground, or nothing where the image does not reach.
        Texel At(const GroundMarkImage& image, glm::vec2 place)
        {
            const glm::vec2 offset = place - image.Centre;
            const glm::vec2 uv(glm::dot(offset, image.Axis) / image.Size.x + 0.5f,
                               glm::dot(offset, glm::vec2(-image.Axis.y, image.Axis.x)) / image.Size.y + 0.5f);
            if (uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f)
                return {};
            const auto x = static_cast<i32>(uv.x * static_cast<f32>(image.Pixels.Width));
            const auto y = static_cast<i32>(uv.y * static_cast<f32>(image.Pixels.Height));
            const auto i = (y * static_cast<i32>(image.Pixels.Width) + x) * 4;
            const auto value = [&](i32 c)
            { return static_cast<f32>(image.Pixels.Rgba[i + c]) / 255.0f; };
            return { value(0), value(1), value(2), value(3) };
        }

        // Red ground colour with a blue line along both edges.
        GroundBandStyle RedWithBlueEdges()
        {
            GroundBandStyle style;
            style.Fill = { 1.0f, 0.0f, 0.0f, 0.4f };
            style.Edge = { 0.0f, 0.0f, 1.0f, 1.0f };
            style.EdgeWidth = 1.0f;
            style.Texel = 0.125f;
            return style;
        }

        GroundMarkImage Bake(const Line& line, const GroundBandStyle& style, std::span<const GroundBandNeighbour> neighbours = {},
                             f32 start = 0.0f, GroundMarkBlend blend = GroundMarkBlend::Paint)
        {
            return BakeGroundBand(line, neighbours, style, blend, start);
        }
    } // namespace

    TEST(GroundMark, ABandHasItsFillItsLinesAndNothingBeside)
    {
        // Slanted, so the image's axis is not the world's.
        const Line line{ { { 10.0f, 20.0f }, 5.0f }, { { 40.0f, 60.0f }, 5.0f } };
        const auto image = Bake(line, RedWithBlueEdges());
        ASSERT_FALSE(image.IsEmpty());
        const glm::vec2 along = glm::normalize(glm::vec2(30.0f, 40.0f)), across(-along.y, along.x), middle(25.0f, 40.0f);
        EXPECT_NEAR(image.Axis.x, along.x, 1e-5f);
        EXPECT_NEAR(image.Axis.y, along.y, 1e-5f);
        for (const f32 side : { -1.0f, 1.0f })
        {
            const Texel fill = At(image, middle + across * (side * 3.0f)), edge = At(image, middle + across * (side * 4.5f));
            EXPECT_NEAR(fill.A, 0.4f, 0.01f);
            EXPECT_GT(fill.R, 0.99f);
            EXPECT_LT(fill.B, 0.01f);
            EXPECT_GT(edge.A, 0.99f);
            EXPECT_GT(edge.B, 0.99f);
            EXPECT_LT(edge.R, 0.01f);
            EXPECT_LT(At(image, middle + across * (side * 5.4f)).A, 0.01f) << "beside the band";
        }
        EXPECT_GT(At(image, line[0].Position - along * 4.0f).A, 0.3f) << "a free end is round";
        EXPECT_LT(At(image, line[0].Position - along * 5.4f).A, 0.01f);
    }

    // One bent line as one mark, and as two marks that know each other: the same picture.
    TEST(GroundMark, ThePiecesOfOneLinePaintEveryPlaceOnce)
    {
        GroundBandStyle style = RedWithBlueEdges();
        style.EdgeDash = 4.0f;
        style.EdgeGap = 2.0f;
        style.Arrow = { 0.0f, 1.0f, 0.0f, 1.0f };
        style.ArrowSpacing = 20.0f;
        style.ArrowSize = 6.0f;
        style.ArrowStroke = 1.0f;
        // The bend lies inside a dash: at the start of one, rounding would decide which piece paints the outside of it.
        constexpr f32 bend = 31.0f;
        const Line line{ { { 0.0f, 0.0f }, 5.0f }, { { bend, 0.0f }, 5.0f }, { { 46.0f, 30.0f }, 7.0f } };
        const auto whole = Bake(line, style);
        const std::span<const GroundBandPoint> all(line);
        const std::array<GroundBandNeighbour, 1> next{ { { all.subspan(1, 2), false } } }, previous{ { { all.subspan(0, 2), true } } };
        const auto first = Bake({ line[0], line[1] }, style, next);
        const auto second = Bake({ line[1], line[2] }, style, previous, bend);

        i32 checked = 0, both = 0;
        for (f32 x = -4.0f; x < 52.0f; x += 0.61f)
        {
            for (f32 z = -6.0f; z < 37.0f; z += 0.61f)
            {
                const Texel want = At(whole, { x, z }), a = At(first, { x, z }), b = At(second, { x, z });
                // Beside a line the three grids round differently: compare flat places only.
                const auto flat = [&](const GroundMarkImage& image)
                {
                    const f32 alpha = At(image, { x, z }).A;
                    for (const glm::vec2 step : { glm::vec2(0.3f, 0.0f), glm::vec2(-0.3f, 0.0f), glm::vec2(0.0f, 0.3f), glm::vec2(0.0f, -0.3f) })
                        if (std::abs(At(image, glm::vec2(x, z) + step).A - alpha) > 0.02f)
                            return false;
                    return true;
                };
                if (!flat(whole) || !flat(first) || !flat(second))
                    continue;
                ++checked;
                both += a.A > 0.02f && b.A > 0.02f;
                const Texel& drawn = a.A > b.A ? a : b;
                ASSERT_NEAR(want.A, drawn.A, 0.02f) << "at " << x << ", " << z;
                if (want.A > 0.1f)
                    ASSERT_NEAR(want.B, drawn.B, 0.02f) << "at " << x << ", " << z;
            }
        }
        EXPECT_GT(checked, 1500);
        EXPECT_EQ(both, 0) << "a place both pieces paint is darker than the rest of the band";
    }

    // The seams between a machine's passes run beside the line: on into its next piece, and straight out
    // at a free end. Measured from one piece alone they turned back round its end, a ring inside the run.
    TEST(GroundMark, ThePassesRunOnIntoTheNextPieceAndStraightOutAtTheEnd)
    {
        GroundBandStyle style;
        style.Fill = { 1.0f, 0.0f, 0.0f, 0.4f };
        style.Lane = { 0.0f, 1.0f, 0.0f, 1.0f };
        style.LaneWidth = 4.0f;
        style.LaneSeam = 0.8f;
        style.Texel = 0.125f;
        const Line line{ { { 0.0f, 0.0f }, 10.0f }, { { 40.0f, 0.0f }, 10.0f }, { { 70.0f, 25.0f }, 10.0f } };
        const auto whole = Bake(line, style);
        const std::span<const GroundBandPoint> all(line);
        const std::array<GroundBandNeighbour, 1> next{ { { all.subspan(1, 2), false } } }, previous{ { { all.subspan(0, 2), true } } };
        const auto first = Bake({ line[0], line[1] }, style, next), second = Bake({ line[1], line[2] }, style, previous);
        const auto isSeam = [](const Texel& texel)
        { return texel.A > 0.9f && texel.G > 0.9f; };

        ASSERT_TRUE(isSeam(At(first, { 20.0f, 4.0f }))) << "a pass is 4 m wide";
        ASSERT_FALSE(isSeam(At(first, { 20.0f, 2.0f })));
        i32 seams = 0, wrong = 0;
        for (f32 x = 30.0f; x < 60.0f; x += 0.37f)
        {
            for (f32 z = -8.0f; z < 24.0f; z += 0.37f)
            {
                const Texel want = At(whole, { x, z }), a = At(first, { x, z }), b = At(second, { x, z });
                if (want.A < 0.1f)
                    continue;
                seams += isSeam(want);
                wrong += isSeam(want) != isSeam(a.A > b.A ? a : b);
            }
        }
        EXPECT_GT(seams, 200);
        // The three grids round differently along a seam's own edges, never in the middle of a pass.
        EXPECT_LT(wrong, seams / 4) << "the seams of the pieces are not those of the whole line";
        EXPECT_FALSE(isSeam(At(first, { 44.0f, 0.0f })) || isSeam(At(second, { 44.0f, 0.0f }))) << "a seam crosses the line at the join";

        EXPECT_TRUE(isSeam(At(first, { -5.0f, 4.0f }))) << "straight out at the free end";
        EXPECT_FALSE(isSeam(At(first, { -4.0f, 0.0f }))) << "and not round it";
    }

    // At a place it leads into, a lift's station, a band has its ground and no line round it.
    TEST(GroundMark, TheLineOpensTowardsAPlaceTheBandLeadsInto)
    {
        const Line line{ { { 0.0f, 0.0f }, 6.0f }, { { 60.0f, 0.0f }, 6.0f } };
        const std::array<GroundBandOpening, 1> station{ { { { 60.0f, 0.0f }, 7.5f } } };
        const auto open = BakeGroundBand(line, {}, RedWithBlueEdges(), GroundMarkBlend::Paint, 0.0f, station);
        const auto closed = Bake(line, RedWithBlueEdges());
        for (f32 turn = -1.5f; turn <= 1.5f; turn += 0.25f)
        {
            const glm::vec2 rim = glm::vec2(60.0f, 0.0f) + 5.5f * glm::vec2(std::cos(turn), std::sin(turn));
            EXPECT_GT(At(closed, rim).B, 0.99f) << "control: a free end closes, at " << turn;
            EXPECT_LT(At(open, rim).B, 0.01f) << "a line round the station, at " << turn;
            EXPECT_NEAR(At(open, rim).A, 0.4f, 0.01f) << "the prepared ground stays, at " << turn;
        }
        for (const f32 side : { -5.5f, 5.5f })
        {
            EXPECT_GT(At(open, { 45.0f, side }).B, 0.99f) << "the lines run along the band until shortly before it";
            EXPECT_GT(At(open, { -2.0f, side * 0.9f }).B, 0.99f) << "and round its other end";
        }
    }

    TEST(GroundMark, TheLineOpensWhereAnotherBandJoins)
    {
        const Line main{ { { 0.0f, 0.0f }, 6.0f }, { { 60.0f, 0.0f }, 6.0f } }, arm{ { { 30.0f, 0.0f }, 4.0f }, { { 30.0f, 40.0f }, 4.0f } };
        const std::array<GroundBandNeighbour, 1> withArm{ { { arm, false } } }, withMain{ { { main, true } } };
        const auto trunk = Bake(main, RedWithBlueEdges(), withArm), branch = Bake(arm, RedWithBlueEdges(), withMain);
        EXPECT_GT(At(trunk, { 10.0f, 5.5f }).B, 0.99f) << "the line runs along the trunk";
        EXPECT_LT(At(trunk, { 30.0f, 5.5f }).B, 0.01f) << "and is open where the arm leaves it";
        EXPECT_LT(At(branch, { 30.0f, 5.0f }).A, 0.01f) << "the trunk paints the ground they share";
        EXPECT_NEAR(At(branch, { 30.0f, 20.0f }).A, 0.4f, 0.01f);
        // The control: without its neighbour the trunk's line runs across the mouth.
        EXPECT_GT(At(Bake(main, RedWithBlueEdges()), { 30.0f, 5.5f }).B, 0.99f);
    }

    TEST(GroundMark, ADyeIsPremultipliedAndAPaintIsNot)
    {
        const Line line{ { { 0.0f, 0.0f }, 5.0f }, { { 30.0f, 0.0f }, 5.0f } };
        GroundBandStyle style;
        style.Fill = { 0.5f, 0.5f, 0.5f, 0.5f };
        const Texel paint = At(Bake(line, style), { 15.0f, 0.0f });
        const Texel dye = At(Bake(line, style, {}, 0.0f, GroundMarkBlend::Dye), { 15.0f, 0.0f });
        EXPECT_NEAR(paint.R, 0.735f, 0.01f) << "linear 0.5 as sRGB";
        EXPECT_NEAR(dye.R, 0.537f, 0.01f) << "linear 0.25 as sRGB";
        EXPECT_NEAR(paint.A, dye.A, 0.001f);
    }

    TEST(GroundMark, ALongBandStaysInsideTheImageLimits)
    {
        const Line line{ { { 0.0f, 0.0f }, 12.0f }, { { 9000.0f, 2000.0f }, 12.0f } };
        const auto image = Bake(line, RedWithBlueEdges());
        ASSERT_FALSE(image.IsEmpty());
        EXPECT_LE(image.Pixels.Width, kGroundMarkMaxSide);
        EXPECT_LE(image.Pixels.Height, kGroundMarkMaxSide);
        EXPECT_GT(At(image, { 4500.0f, 1000.0f }).A, 0.3f);

        // Wide and long at once: the number of texels is what limits it.
        const auto field = Bake({ { { 0.0f, 0.0f }, 400.0f }, { { 1500.0f, 0.0f }, 400.0f } }, RedWithBlueEdges());
        EXPECT_LE(static_cast<u64>(field.Pixels.Width) * field.Pixels.Height, static_cast<u64>(kGroundMarkMaxTexels) * 102 / 100);
    }

    TEST(GroundMark, BadInputDrawsNothing)
    {
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        const GroundBandStyle style = RedWithBlueEdges();
        EXPECT_TRUE(Bake({ { { 0.0f, 0.0f }, 5.0f } }, style).IsEmpty());
        EXPECT_TRUE(Bake({ { { 0.0f, 0.0f }, 5.0f }, { { nan, 0.0f }, 5.0f } }, style).IsEmpty());
        EXPECT_TRUE(Bake({ { { 0.0f, 0.0f }, 0.0f }, { { 9.0f, 0.0f }, 5.0f } }, style).IsEmpty());
        GroundBandStyle broken = style;
        broken.EdgeWidth = nan;
        EXPECT_TRUE(Bake({ { { 0.0f, 0.0f }, 5.0f }, { { 9.0f, 0.0f }, 5.0f } }, broken).IsEmpty());
        GroundMarkPlacement placement;
        EXPECT_TRUE(placement.IsValid());
        placement.Size.y = 0.0f;
        EXPECT_FALSE(placement.IsValid());
        placement = {};
        placement.Axis = { 0.0f, 0.0f };
        EXPECT_FALSE(placement.IsValid());
    }

    TEST(GroundMark, ADiscIsRoundWithItsRim)
    {
        GroundDiscStyle style;
        style.Fill = { 1.0f, 1.0f, 1.0f, 0.5f };
        style.Rim = { 1.0f, 0.0f, 0.0f, 1.0f };
        style.RimWidth = 0.25f;
        const auto image = BakeGroundDisc(style, GroundMarkBlend::Paint);
        ASSERT_FALSE(image.IsEmpty());
        for (const glm::vec2 way : { glm::vec2(1.0f, 0.0f), glm::vec2(0.0f, -1.0f), glm::normalize(glm::vec2(-1.0f, 1.0f)) })
        {
            EXPECT_NEAR(At(image, way * 0.5f).A, 0.5f, 0.01f);
            EXPECT_LT(At(image, way * 0.9f).G, 0.01f);
            EXPECT_GT(At(image, way * 0.9f).A, 0.99f);
            EXPECT_LT(At(image, way * 1.03f).A, 0.01f);
        }
    }
} // namespace OloEngine::Tests
