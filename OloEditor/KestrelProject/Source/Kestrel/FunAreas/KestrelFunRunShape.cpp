#include "OloEnginePCH.h"

#include "Kestrel/FunAreas/KestrelFunRunShape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Kestrel::FunRuns
{
    using namespace OloEngine;

    namespace
    {
        constexpr i64 kUnbounded = std::numeric_limits<i64>::max() / 4;
        // Getting up, turning the sled over and sitting down again.
        constexpr u32 kGetUpMilliseconds = 40'000;
        // People keep this much of what they think a curve holds, thousandths of v².
        constexpr i64 kMargin = 680;
        // Flying off a wave ends in the snow beside the run from this many tenths of kLiftOff.
        constexpr i64 kFlightLimit = 17;

        // A line of metres with its running length.
        struct Dense
        {
            TArray<glm::dvec2> Points;
            TArray<f64> Along;

            void Add(const glm::dvec2& point)
            {
                if (!Points.IsEmpty())
                {
                    const glm::dvec2 way = point - Points.Last();
                    const f64 length = std::sqrt(way.x * way.x + way.y * way.y);
                    if (length < 1e-6)
                        return;
                    Along.Add(Along.Last() + length);
                }
                else
                    Along.Add(0.0);
                Points.Add(point);
            }
        };

        // The radius of the circle through three steps, cm; 0 on a line as good as straight.
        i32 RadiusAt(std::span<const Step> line, i32 i, i32 reach)
        {
            const i32 last = static_cast<i32>(line.size()) - 1;
            const Step& a = line[static_cast<sizet>(std::max(i - reach, 0))];
            const Step& b = line[static_cast<sizet>(i)];
            const Step& c = line[static_cast<sizet>(std::min(i + reach, last))];
            const i64 abx = b.X - a.X, abz = b.Z - a.Z, bcx = c.X - b.X, bcz = c.Z - b.Z, acx = c.X - a.X, acz = c.Z - a.Z;
            const i64 cross = std::abs(abx * bcz - abz * bcx);
            const i64 ab = SquareRoot(abx * abx + abz * abz), bc = SquareRoot(bcx * bcx + bcz * bcz), ac = SquareRoot(acx * acx + acz * acz);
            if (cross == 0 || ab == 0 || bc == 0)
                return 0;
            const i64 radius = ab * bc / 2 * ac / cross;
            return radius >= 20'000 ? 0 : static_cast<i32>(std::max<i64>(radius, 100));
        }

        i64 Gravity(i32 slope, i32 friction)
        {
            return 2 * static_cast<i64>(Tuning::kGravity) * Tuning::kStepCm * (slope - friction) / 1'000;
        }

        // The n-th piece of a kind thrills less than the first.
        i32 Fresh(i32 before)
        {
            return std::max(100 - 15 * before, 25);
        }
    } // namespace

    i64 SquareRoot(i64 value)
    {
        if (value <= 0)
            return 0;
        // Newton from above: whole numbers only, so no rounding mode can change it.
        i64 root = value;
        i64 next = value / 2 + 1;
        while (next < root)
        {
            root = next;
            next = (root + value / root) / 2;
        }
        return root;
    }

    Layout Lay(std::span<const glm::dvec2> points, std::span<const u32> waves)
    {
        Layout out;
        if (points.size() < 2 || points.size() > 255 || waves.size() != points.size())
            return out;
        const auto count = static_cast<i32>(points.size());
        TArray<f64> lengths;
        for (i32 i = 1; i < count; ++i)
        {
            const glm::dvec2 way = points[static_cast<sizet>(i)] - points[static_cast<sizet>(i - 1)];
            lengths.Add(std::sqrt(way.x * way.x + way.y * way.y));
            if (!(lengths.Last() > 0.5) || lengths.Last() * 100.0 > Tuning::kMaxLengthCm)
                return out;
        }
        Dense dense;
        // Along the line, metres: where each curve begins and ends.
        struct Bend
        {
            i32 Point = 0;
            f64 From = 0.0;
            f64 To = 0.0;
        };
        TArray<Bend> bends;
        dense.Add(points[0]);
        for (i32 i = 1; i + 1 < count; ++i)
        {
            const glm::dvec2 at = points[static_cast<sizet>(i)];
            const glm::dvec2 in = (at - points[static_cast<sizet>(i - 1)]) / lengths[i - 1];
            const glm::dvec2 on = (points[static_cast<sizet>(i + 1)] - at) / lengths[i];
            const f64 cosine = in.x * on.x + in.y * on.y;
            const f64 tangent = std::min({ Tuning::kCornerMetres, 0.48 * lengths[i - 1], 0.48 * lengths[i] });
            if (cosine > Tuning::kStraightCosine)
            {
                dense.Add(at);
                continue;
            }
            const glm::dvec2 begin = at - in * tangent, end = at + on * tangent;
            dense.Add(begin);
            const f64 from = dense.Along.Last();
            constexpr i32 kArc = 24;
            for (i32 k = 1; k <= kArc; ++k)
            {
                const f64 t = static_cast<f64>(k) / kArc, s = 1.0 - t;
                dense.Add(begin * (s * s) + at * (2.0 * s * t) + end * (t * t));
            }
            bends.Add({ i, from, dense.Along.Last() });
        }
        dense.Add(points[static_cast<sizet>(count - 1)]);
        const f64 length = dense.Along.Last();
        if (length * 100.0 > Tuning::kMaxLengthCm)
            return out;

        constexpr f64 kStep = Tuning::kStepCm / 100.0;
        const i32 steps = static_cast<i32>(length / kStep) + 1;
        i32 next = 1;
        for (i32 i = 0; i < steps; ++i)
        {
            const f64 along = kStep * i;
            while (next + 1 < dense.Points.Num() && dense.Along[next] < along)
                ++next;
            const f64 span = dense.Along[next] - dense.Along[next - 1];
            const f64 share = span > 0.0 ? std::clamp((along - dense.Along[next - 1]) / span, 0.0, 1.0) : 0.0;
            const glm::dvec2 at = dense.Points[next - 1] + (dense.Points[next] - dense.Points[next - 1]) * share;
            out.Line.Add({ static_cast<i32>(std::llround(at.x * 100.0)), static_cast<i32>(std::llround(at.y * 100.0)), 0 });
        }
        const auto stepAt = [&](f64 along)
        { return static_cast<u16>(std::clamp(static_cast<i32>(along / kStep), 0, steps - 1)); };
        i32 bend = 0;
        f64 free = 0.0; // where the stretch after point i begins
        for (i32 i = 0; i + 1 < count; ++i)
        {
            if (bend < bends.Num() && bends[bend].Point == i)
            {
                out.Pieces.Add({ PieceKind::Curve, static_cast<u8>(i), stepAt(bends[bend].From), stepAt(bends[bend].To) });
                free = bends[bend].To;
                ++bend;
            }
            else if (i > 0)
            {
                // A point on a straight: its own place on the line.
                for (i32 k = 0; k < dense.Points.Num(); ++k)
                {
                    if (dense.Along[k] >= free && glm::all(glm::equal(dense.Points[k], points[static_cast<sizet>(i)])))
                    {
                        free = dense.Along[k];
                        break;
                    }
                }
            }
            if (waves[static_cast<sizet>(i)] == 0)
                continue;
            f64 until = length;
            if (bend < bends.Num() && bends[bend].Point == i + 1)
                until = bends[bend].From;
            else if (i + 2 < count)
            {
                const glm::dvec2 way = points[static_cast<sizet>(i + 1)] - (i == 0 ? points[0] : points[static_cast<sizet>(i)]);
                until = free + std::sqrt(way.x * way.x + way.y * way.y);
            }
            // Whole waves in the middle of the stretch, as many as fit with room before and after, at most five.
            constexpr f64 kWave = Tuning::kWaveLengthCm / 100.0;
            const i32 fit = std::min(static_cast<i32>((until - free - 8.0) / kWave), 5);
            if (fit < 1)
                continue;
            const f64 middle = 0.5 * (free + until), half = 0.5 * kWave * fit;
            out.Pieces.Add({ PieceKind::Waves, static_cast<u8>(i), stepAt(middle - half), stepAt(middle + half) });
        }
        return out;
    }

    Course MakeCourse(std::span<const Step> line, std::span<const Piece> pieces, const std::function<i32(i32)>& size)
    {
        Course course;
        const auto count = static_cast<i32>(line.size());
        if (count < 2)
            return course;
        course.LengthCm = (count - 1) * Tuning::kStepCm;
        course.DropCm = line[0].Height - line[static_cast<sizet>(count - 1)].Height;
        course.Slope.SetNum(count);
        course.Radius.SetNum(count);
        course.Wall.SetNum(count);
        course.Wave.SetNum(count);
        for (i32 i = 0; i < count; ++i)
        {
            // Over twelve metres: the ground is known every few metres only, and a sled is no needle.
            const i32 from = std::max(i - 2, 0), to = std::min(i + 4, count - 1);
            course.Slope[i] = from < to ? (line[static_cast<sizet>(from)].Height - line[static_cast<sizet>(to)].Height) * 1'000 / ((to - from) * Tuning::kStepCm)
                                        : 0;
            course.Radius[i] = 0;
            course.Wall[i] = 0;
            course.Wave[i] = 0;
        }
        for (i32 p = 0; p < static_cast<i32>(pieces.size()); ++p)
        {
            const Piece& piece = pieces[static_cast<sizet>(p)];
            const i32 height = std::max(size(p), 0);
            for (i32 i = piece.First; i <= std::min<i32>(piece.Last, count - 1); ++i)
            {
                if (piece.Kind == PieceKind::Waves)
                {
                    course.Wave[i] = height;
                    continue;
                }
                course.Radius[i] = RadiusAt(line, i, 2);
                course.Wall[i] = height;
            }
            course.Pieces.Add(piece);
        }
        return course;
    }

    i64 HoldsSquared(i32 radius, i32 wall, i32 grip)
    {
        if (radius <= 0)
            return kUnbounded;
        const i64 bank = static_cast<i64>(std::max(wall, 0)) * 1'000 / Tuning::kWallWidthCm;
        const i64 sideways = (bank + grip) * 1'000 / std::max<i64>(1'000 - bank * grip / 1'000, 200);
        return sideways * Tuning::kGravity * radius / 1'000;
    }

    Ride RideDown(const Course& course, const Surface& surface, const Rider& rider, TArray<i32>* speeds)
    {
        Ride ride;
        const i32 count = course.Slope.Num();
        if (speeds)
            speeds->Reset();
        if (count < 2)
            return ride;
        const i64 liked = LikedSpeed(rider.Nerve);
        const i64 likedSquared = liked * liked;
        const i64 push = static_cast<i64>(Tuning::kPushSpeed) * Tuning::kPushSpeed;
        // Feet hold less on ice.
        const i64 brake = 2 * static_cast<i64>(Tuning::kBrake) * std::min(surface.Grip, 250) / 250 * Tuning::kStepCm;

        // The fastest they want to be at every step: what they like, what they think a curve
        // holds, and slow enough to brake for whatever they see coming. On a hill as steep as
        // feet can hold, or for what lies out of sight, that is no help.
        TArray<i64> most;
        TArray<i64> slows; // v² their feet take off over the step
        most.SetNum(count);
        slows.SetNum(count);
        for (i32 i = 0; i < count; ++i)
        {
            most[i] = i + 1 == count ? 200 * 200 : likedSquared;
            if (i + 1 < count && course.Radius[i] > 0)
                most[i] = std::min(most[i], HoldsSquared(course.Radius[i], course.Wall[i], surface.Grip) * kMargin / 1'000 * (1'000 + rider.Error) / 1'000);
            slows[i] = std::max<i64>(brake - Gravity(course.Slope[i], surface.Friction), 0);
        }
        TArray<i64> wants;
        wants.SetNum(count);
        for (i32 i = 0; i < count; ++i)
        {
            i64 want = most[i];
            i64 slowed = 0;
            for (i32 k = i + 1; k <= std::min(i + Tuning::kSeesSteps, count - 1); ++k)
            {
                slowed += slows[k - 1];
                want = std::min(want, most[k] + slowed);
            }
            wants[i] = std::max(want, push);
        }

        i64 squared = push;
        i64 millis = 0;
        i64 topSquared = squared;
        i32 piece = 0;
        i32 thrill = 0; // the strongest moment of the piece they are in, thousandths
        bool flew = false;
        i32 curves = 0, waves = 0, points = 0, plain = 0;
        const auto leave = [&]
        {
            const Piece& done = course.Pieces[piece];
            if (done.Kind == PieceKind::Curve)
                points += 10 * thrill / 100 * Fresh(curves++) / 100;
            else
            {
                points += (thrill >= 400 ? (flew ? 100 : 60) : 10) * Fresh(waves++) / 100;
                ride.Flights += flew ? 1 : 0;
            }
            thrill = 0;
            flew = false;
            plain = 0;
            ++piece;
        };
        for (i32 i = 0; i < count; ++i)
        {
            const i64 speed = std::max<i64>(SquareRoot(squared), 1);
            topSquared = std::max(topSquared, squared);
            if (speeds)
                speeds->Add(static_cast<i32>(speed));
            while (piece < course.Pieces.Num() && i > course.Pieces[piece].Last)
                leave();
            if (piece < course.Pieces.Num() && i >= course.Pieces[piece].First)
            {
                bool falls = false;
                if (course.Pieces[piece].Kind == PieceKind::Curve)
                {
                    const i64 holds = HoldsSquared(course.Radius[i], course.Wall[i], surface.Grip);
                    if (holds < kUnbounded)
                        thrill = std::max(thrill, static_cast<i32>(std::min<i64>(squared * 1'000 / std::max<i64>(holds, 1), 1'000)));
                    falls = squared > holds;
                }
                else
                {
                    const i64 lift = squared * course.Wave[i];
                    thrill = std::max(thrill, static_cast<i32>(std::min<i64>(speed, 1'000)));
                    flew |= lift > Tuning::kLiftOff;
                    falls = lift > Tuning::kLiftOff * kFlightLimit / 10 * (1'000 - rider.Error) / 1'000;
                }
                if (falls && !ride.Fell())
                {
                    ride.FallStep = i;
                    ride.FallPiece = piece;
                    millis += kGetUpMilliseconds;
                    squared = push;
                }
            }
            else if ((plain += Tuning::kStepCm) == 12'000)
                points -= 40;
            if (i + 1 == count)
                break;
            const i64 before = squared;
            i64 after = squared + Gravity(course.Slope[i], surface.Friction) - squared * Tuning::kDragPermille / 1'000 * Tuning::kStepCm / 10'000;
            if (after > wants[i + 1])
                after = std::max(wants[i + 1], after - brake);
            if (after <= push)
            {
                after = push;
                ride.PushedCm += i > 3 ? Tuning::kStepCm : 0;
            }
            squared = after;
            millis += static_cast<i64>(Tuning::kStepCm) * 1'000 / std::max<i64>(SquareRoot((before + after) / 2), 1);
        }
        while (piece < course.Pieces.Num())
            leave();
        ride.Milliseconds = static_cast<u32>(std::min<i64>(millis, 7'200'000));
        ride.TopSpeed = static_cast<i32>(SquareRoot(topSquared));
        ride.EndSpeed = static_cast<i32>(SquareRoot(squared));

        // Tenths of a point until here.
        const i64 riding = std::max<i64>(millis - (ride.Fell() ? kGetUpMilliseconds : 0), 1);
        const i64 average = static_cast<i64>(course.LengthCm) * 1'000 / riding;
        points += std::min(course.LengthCm / 400, 200);
        points += static_cast<i32>(std::min<i64>(average * 200 / std::max<i64>(liked * 85 / 100, 1), 200));
        points -= ride.TopSpeed > liked * 125 / 100 ? 150 : 0;
        points -= std::min(ride.PushedCm / 50, 200);
        points -= ride.Fell() ? 250 : 0;
        ride.Fun = std::clamp(points / 10, 0, 100);
        return ride;
    }

    std::string_view Describe(Warning warning)
    {
        switch (warning)
        {
            case Warning::None:
                return "";
            case Warning::TooSlow:
                return "Too flat here: people have to push their sleds.";
            case Warning::NoRoom:
                return "No room to stop: let the run end on flatter ground.";
            case Warning::TooFast:
                return "Too fast here: nobody can brake enough.";
            case Warning::TooSteep:
                return "Too steep here: lead the line across the slope.";
            case Warning::WavesHigh:
                return "Sleds fly off these waves: make them lower or put a curve before them.";
            case Warning::Curve:
                return "Too fast for this curve: make its wall higher or the way to it flatter.";
        }
        return "";
    }

    Assessment Assess(const Course& course, const Surface& surface, i32 maxSlopePermille)
    {
        Assessment out;
        const i32 count = course.Slope.Num();
        out.LengthCm = course.LengthCm;
        out.DropCm = course.DropCm;
        out.Ordinary = RideDown(course, surface, Rider{}, &out.Speeds);
        const auto warn = [&](Warning warning, i32 step)
        {
            if (warning > out.Worst)
            {
                out.Worst = warning;
                out.WorstStep = step;
            }
        };
        for (i32 i = 0; i < count; ++i)
        {
            const i32 speed = out.Speeds[i];
            out.Paces.Add(speed <= Tuning::kEasySpeed ? Pace::Easy : speed <= Tuning::kFastSpeed ? Pace::Fast
                                                                                                  : Pace::TooFast);
            out.SteepestPermille = std::max(out.SteepestPermille, course.Slope[i]);
            if (speed > Tuning::kFastSpeed)
                warn(Warning::TooFast, i);
        }
        const auto redden = [&](i32 from, i32 to)
        {
            for (i32 i = std::max(from, 0); i <= std::min(to, count - 1); ++i)
                out.Paces[i] = Pace::TooFast;
        };
        for (i32 i = 0; i < count; ++i)
        {
            if (course.Slope[i] > maxSlopePermille)
            {
                redden(i, i);
                warn(Warning::TooSteep, i);
            }
        }
        for (const Piece& piece : course.Pieces)
        {
            out.Curves += piece.Kind == PieceKind::Curve ? 1 : 0;
            out.Waves += piece.Kind == PieceKind::Waves ? 1 : 0;
            for (i32 i = piece.First; i <= piece.Last && i < count; ++i)
            {
                const i64 squared = static_cast<i64>(out.Speeds[i]) * out.Speeds[i];
                if (piece.Kind == PieceKind::Curve && squared > HoldsSquared(course.Radius[i], course.Wall[i], surface.Grip) * 9 / 10)
                {
                    // The way into the curve is what the player can change.
                    redden(piece.First - 12, piece.Last);
                    warn(Warning::Curve, i);
                    break;
                }
                if (piece.Kind == PieceKind::Waves && squared * course.Wave[i] > Tuning::kLiftOff * 13 / 10)
                {
                    redden(piece.First, piece.Last);
                    warn(Warning::WavesHigh, i);
                    break;
                }
            }
        }
        if (out.Ordinary.EndSpeed > Tuning::kFinishSpeed)
            warn(Warning::NoRoom, count - 1);
        if (out.Ordinary.PushedCm > 2'000)
        {
            for (i32 i = 4; i < count; ++i)
            {
                if (out.Speeds[i] <= Tuning::kPushSpeed)
                {
                    warn(Warning::TooSlow, i);
                    break;
                }
            }
        }
        // Ten people as they come: careful and daring, some who overrate themselves.
        constexpr std::array<Rider, 10> kPeople{ { { 50, -300 }, { 150, -100 }, { 250, 0 }, { 350, 200 }, { 450, 100 }, { 550, -200 }, { 650, 300 }, { 750, 50 }, { 850, 420 }, { 950, 480 } } };
        for (const Rider& rider : kPeople)
            out.FallsInTen += RideDown(course, surface, rider).Fell() ? 1 : 0;
        return out;
    }

    std::string_view Unrideable(std::span<const Step> line, i32& step)
    {
        step = -1;
        const auto count = static_cast<i32>(line.size());
        if (count * Tuning::kStepCm < Tuning::kMinLengthCm)
        {
            step = count - 1;
            return "Make the run at least 100 m long.";
        }
        i32 lowest = line[0].Height;
        for (i32 i = 1; i < count; ++i)
        {
            const i32 height = line[static_cast<sizet>(i)].Height;
            if (height > lowest + Tuning::kMaxRiseCm)
            {
                step = i;
                return "The line goes uphill here. A sled only goes down.";
            }
            lowest = std::min(lowest, height);
        }
        const i64 drop = line[0].Height - line[static_cast<sizet>(count - 1)].Height;
        if (drop * 1'000 < static_cast<i64>(count - 1) * Tuning::kStepCm * 40)
        {
            step = count - 1;
            return "This ground is too flat for sleds. Start higher up.";
        }
        return {};
    }

    u32 ClimbSeconds(i32 lengthCm, i32 riseCm)
    {
        // 4 km/h is 0.9 s a metre.
        return static_cast<u32>(std::max<i64>(static_cast<i64>(lengthCm) * 9 / 1'000 + std::max(riseCm, 0) * 6ll / 100, 30));
    }

    i32 WallFromSnow(i32 waterMm)
    {
        return static_cast<i32>(std::clamp<i64>(static_cast<i64>(waterMm) * Tuning::kWallCmPer100Mm / 100, 0, 1'000));
    }
} // namespace Kestrel::FunRuns
