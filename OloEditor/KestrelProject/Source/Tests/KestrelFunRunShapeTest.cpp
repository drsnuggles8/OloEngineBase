// OLO_TEST_LAYER: unit
//
// The line of a toboggan run and the ride down it (#2185): what a wall, a steep piece,
// ice and flat ground do. Plain numbers without a scene.

#include "OloEnginePCH.h"

#include "Kestrel/FunAreas/KestrelFunRunShape.h"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace F = FunRuns;

    namespace
    {
        constexpr F::Surface kPacked{ 50, 250 };
        constexpr F::Surface kIce{ 30, 130 };
        constexpr F::Surface kSlush{ 85, 200 };
        constexpr i32 kSteepest = 180;

        // Six stretches of 110 m that wind down a plane falling `grade` along +X, waves on the third.
        struct Serpentine
        {
            F::Layout Laid;

            explicit Serpentine(f64 grade, u32 waves = 0)
            {
                std::vector<glm::dvec2> points{ { 100.0, 500.0 } };
                for (i32 i = 0; i < 6; ++i)
                    points.push_back(points.back() + glm::dvec2(66.0, i % 2 == 0 ? 88.0 : -88.0));
                std::vector<u32> heights(points.size(), 0);
                heights[2] = waves;
                Laid = F::Lay(points, heights);
                for (F::Step& step : Laid.Line)
                    step.Height = 20'000 - static_cast<i32>(std::lround(step.X * grade));
            }

            [[nodiscard]] F::Course With(i32 wall, i32 waves = 0) const
            {
                return F::MakeCourse({ Laid.Line.GetData(), static_cast<sizet>(Laid.Line.Num()) }, { Laid.Pieces.GetData(), static_cast<sizet>(Laid.Pieces.Num()) },
                                     [&](i32 piece)
                                     { return Laid.Pieces[piece].Kind == F::PieceKind::Curve ? wall : waves; });
            }
        };
    } // namespace

    TEST(KestrelFunRunShape, TheLineRoundsItsCornersInStepsOfTwoMetres)
    {
        const Serpentine run(0.17, 30);
        const auto& line = run.Laid.Line;
        ASSERT_GT(line.Num(), 200);
        EXPECT_LT((line.Num() - 1) * F::Tuning::kStepCm, 66'000) << "a rounded corner is shorter than a sharp one";
        for (i32 i = 1; i < line.Num(); ++i)
        {
            const f64 step = std::hypot(line[i].X - line[i - 1].X, line[i].Z - line[i - 1].Z);
            EXPECT_GT(step, 150.0);
            EXPECT_LT(step, 201.5);
        }
        i32 curves = 0, waves = 0, last = -1;
        for (const F::Piece& piece : run.Laid.Pieces)
        {
            EXPECT_GT(static_cast<i32>(piece.First), last) << "pieces follow each other";
            EXPECT_GE(piece.Last, piece.First);
            last = piece.Last;
            (piece.Kind == F::PieceKind::Curve ? curves : waves) += 1;
        }
        EXPECT_EQ(curves, 5);
        EXPECT_EQ(waves, 1);
        EXPECT_LT(last, line.Num());
        // The same line every time, and nothing for a line that is none.
        EXPECT_EQ(Serpentine(0.17, 30).Laid.Line, line);
        const std::vector<glm::dvec2> twice{ { 5.0, 5.0 }, { 5.0, 5.0 } }, tooLong{ { 0.0, 0.0 }, { 1'600.0, 0.0 } };
        const std::vector<u32> none(2, 0);
        EXPECT_TRUE(F::Lay(twice, none).Line.IsEmpty());
        EXPECT_TRUE(F::Lay(tooLong, none).Line.IsEmpty());
    }

    // A wave stretch after a curve stops at a collinear straight point instead of overshooting into the next curve.
    TEST(KestrelFunRunShape, WavesAfterACurveDoNotOvershootACollinearPointIntoTheNextCurve)
    {
        const std::vector<glm::dvec2> points{ { 0.0, 0.0 }, { 60.0, 0.0 }, { 60.0, 45.0 }, { 60.0, 65.0 }, { 120.0, 65.0 } };
        const std::vector<u32> waves{ 0, 30, 0, 0, 0 };
        const F::Layout laid = F::Lay(points, waves);
        ASSERT_EQ(laid.Pieces.Num(), 3);
        EXPECT_EQ(laid.Pieces[0].Kind, F::PieceKind::Curve);
        EXPECT_EQ(laid.Pieces[1].Kind, F::PieceKind::Waves);
        EXPECT_EQ(laid.Pieces[2].Kind, F::PieceKind::Curve);
        EXPECT_LT(laid.Pieces[0].Last, laid.Pieces[1].First);
        EXPECT_LT(laid.Pieces[1].Last, laid.Pieces[2].First);
    }

    // What the player pulls the wall up for: more speed through the curve.
    TEST(KestrelFunRunShape, AHigherWallHoldsMoreSpeedAndIceLess)
    {
        EXPECT_GT(F::HoldsSquared(1'500, 100, 250), F::HoldsSquared(1'500, 0, 250));
        EXPECT_GT(F::HoldsSquared(1'500, 150, 250), F::HoldsSquared(1'500, 100, 250));
        EXPECT_GT(F::HoldsSquared(3'000, 100, 250), F::HoldsSquared(1'500, 100, 250));
        EXPECT_LT(F::HoldsSquared(1'500, 100, 130), F::HoldsSquared(1'500, 100, 250));

        const Serpentine run(0.17, 30);
        const auto flat = F::RideDown(run.With(0, 30), kPacked, {}), walled = F::RideDown(run.With(100, 30), kPacked, {});
        EXPECT_FALSE(flat.Fell());
        EXPECT_FALSE(walled.Fell());
        EXPECT_LT(walled.Milliseconds, flat.Milliseconds) << "without walls people brake before every curve";
        EXPECT_GT(walled.Fun, flat.Fun);
        EXPECT_GT(walled.Fun, 50);
    }

    // Too fast is a warning at the place that causes it, not a refusal.
    TEST(KestrelFunRunShape, ASteepWayIntoABareCurveTipsPeopleOverAndAWallHelps)
    {
        const Serpentine easy(0.17), steep(0.27), wall(0.45);
        const auto good = F::Assess(easy.With(100), kPacked, kSteepest);
        EXPECT_LE(good.FallsInTen, 1);
        EXPECT_TRUE(good.ForFamilies());
        EXPECT_EQ(good.Worst, F::Warning::None);

        const auto bad = F::Assess(steep.With(0), kPacked, kSteepest);
        EXPECT_GE(bad.FallsInTen, 9);
        EXPECT_FALSE(bad.ForFamilies());
        EXPECT_EQ(bad.Worst, F::Warning::Curve);
        ASSERT_GE(bad.WorstStep, 0);
        ASSERT_LT(bad.WorstStep, bad.Paces.Num());
        EXPECT_EQ(bad.Paces[bad.WorstStep], F::Pace::TooFast) << "red where it happens";
        EXPECT_FALSE(F::Describe(bad.Worst).empty());

        EXPECT_LE(F::Assess(steep.With(150), kPacked, kSteepest).FallsInTen, 2) << "the wall holds them";
        const auto away = F::Assess(wall.With(150), kPacked, kSteepest);
        EXPECT_EQ(away.FallsInTen, 10) << "no wall is high enough where nobody can brake";
        EXPECT_GT(away.Ordinary.TopSpeed, F::Tuning::kFastSpeed);
        i32 step = -1;
        EXPECT_TRUE(F::Unrideable({ wall.Laid.Line.GetData(), static_cast<sizet>(wall.Laid.Line.Num()) }, step).empty()) << "it may be built all the same";
    }

    TEST(KestrelFunRunShape, TheSnowDecidesHowARunRides)
    {
        const Serpentine run(0.17, 30);
        const auto packed = F::Assess(run.With(100, 30), kPacked, kSteepest);
        EXPECT_GE(F::Assess(run.With(100, 30), kIce, kSteepest).FallsInTen, packed.FallsInTen + 4);
        EXPECT_GT(F::RideDown(run.With(100, 30), kSlush, {}).Milliseconds, packed.Ordinary.Milliseconds);
        // Flat ground: they push, and the player is told.
        const Serpentine flat(0.04);
        const auto pushed = F::Assess(flat.With(100), kPacked, kSteepest);
        EXPECT_EQ(pushed.Worst, F::Warning::TooSlow);
        EXPECT_LT(pushed.Ordinary.Fun, 10);
        EXPECT_EQ(pushed.FallsInTen, 0);
        // Low snow makes low walls.
        EXPECT_LT(F::WallFromSnow(60), F::WallFromSnow(120));
        EXPECT_EQ(F::WallFromSnow(0), 0);
    }

    TEST(KestrelFunRunShape, ACarefulChildIsSlowerThanADaringRiderAndBothRideTheSameTwice)
    {
        const Serpentine run(0.17, 30);
        const auto course = run.With(100, 30);
        const auto child = F::RideDown(course, kPacked, { 50, 0 }), daring = F::RideDown(course, kPacked, { 950, 0 });
        EXPECT_LT(child.TopSpeed, daring.TopSpeed);
        EXPECT_GT(child.Milliseconds, daring.Milliseconds);
        EXPECT_LE(child.TopSpeed, F::LikedSpeed(50) + 20);
        const auto again = F::RideDown(course, kPacked, { 950, 0 });
        EXPECT_EQ(again.Milliseconds, daring.Milliseconds);
        EXPECT_EQ(again.Fun, daring.Fun);
    }

    TEST(KestrelFunRunShape, ALineThatRisesOrIsTooShortCannotBeRidden)
    {
        Serpentine run(0.17);
        std::span<const F::Step> line{ run.Laid.Line.GetData(), static_cast<sizet>(run.Laid.Line.Num()) };
        i32 step = -1;
        EXPECT_TRUE(F::Unrideable(line, step).empty());
        EXPECT_FALSE(F::Unrideable(line.first(20), step).empty()) << "forty metres are no run";
        for (i32 i = 100; i < 160; ++i)
            run.Laid.Line[i].Height += (i - 100) * 60;
        EXPECT_FALSE(F::Unrideable(line, step).empty());
        EXPECT_GE(step, 100) << "at the rise";
        EXPECT_LE(step, 160);
    }

    TEST(KestrelFunRunShape, WholeSquareRoots)
    {
        for (const i64 root : { 0ll, 1ll, 2ll, 3ll, 90ll, 65'535ll, 2'000'000'000ll })
        {
            EXPECT_EQ(F::SquareRoot(root * root), root);
            if (root > 1)
                EXPECT_EQ(F::SquareRoot(root * root - 1), root - 1);
        }
    }
} // namespace Kestrel::Tests
