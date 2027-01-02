#include "OloEnginePCH.h"

#include "Kestrel/Presentation/LiftBoarding.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

namespace Kestrel::LiftBoarding
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kTwoPi = 2.0f * std::numbers::pi_v<f32>;

        // ── Look only: nothing here reaches the simulation (EXP-05) ──
        // One file of people: a ski's length less what slips beside the next one's tails.
        constexpr f32 kFileSpacing = 1.6f;
        constexpr f32 kFileWidth = 0.95f;
        constexpr u32 kFiles = 4;
        // The queue widens from the head's files to four between these places.
        constexpr f32 kWidenFrom = 2.0f;
        constexpr f32 kWidenTo = 10.0f;
        // Every other row stands this far to one side, the rest to the other: the tips of the skis
        // slip in between the tails ahead, and nobody stands on anybody's skis.
        constexpr f32 kRowAside = 0.24f;
        constexpr f32 kUntidyAcross = 0.14f;
        constexpr f32 kUntidyAlong = 0.24f;
        constexpr f32 kUntidyYaw = 0.22f;
        constexpr f32 kCornerRadius = 0.6f;
        constexpr f32 kLaneCorner = 1.8f;  // likewise where a folded queue turns, four abreast
        constexpr f32 kCornerHolds = 0.6f; // and how many metres of a straight queue have room there: one row at most
        // The row moves up over kShuffleSeconds, each place a moment after the one ahead.
        constexpr f32 kShuffleSeconds = 1.2f;
        constexpr f32 kWavePerPlace = 0.2f;
        constexpr f32 kWaveMost = 2.6f;  // no more: ForgottenAfterSeconds
        constexpr f32 kWalkSpeed = 1.1f; // metres a second, on skis among others
        constexpr f32 kReadyAt = 0.2f;
        // The second of two leaves a moment after the first.
        constexpr f32 kSecondLater = 0.7f;
        constexpr f32 kAbreast = 0.42f; // arms and poles of two who step along need it
        constexpr f32 kBesideSpread = 0.45f;
        constexpr f32 kLastSteps = 1.2f;
        // Fidgets: half a waiting clip, which may linger, then nothing for a moment.
        constexpr f32 kClipSeconds = 6.0f;
        constexpr f32 kFidgetSeconds = 0.5f * kClipSeconds;
        constexpr f32 kFidgetEvery = 7.0f;
        constexpr f32 kFidgetMore = 9.0f;
        constexpr f32 kFidgetPause = 1.5f;
        // Into a stance of its own, and out of it before it does anything else.
        constexpr f32 kGestureShare = 0.033f;
        constexpr f32 kGestureSeconds = 2.4f; // from its beginning until it ends, which takes kIntoWay
        constexpr f32 kOwnWay = 0.6f;         // how often it is the person's own way to stand
        constexpr f32 kTalkEvery = 26.0f;
        // Two talk once they have stood side by side for this long: the queue shows somebody
        // who joined up to a tick (60 s) late, and the first talk must not cut a scene short.
        constexpr f32 kTalkAfter = 80.0f;
        // The attendant's help at a chair or a tow: from this long before rider and carrier meet.
        constexpr f32 kHelpBefore = 1.4f;
        constexpr f32 kHelpSeconds = 3.0f;
        // AttendantBar and the way of the bar in it, as in skier_motion.py: made for a rope of 3 m/s, held by
        // the metres the bar has come, so the hand is on it at any speed.
        constexpr f32 kBarClipSeconds = 3.0f;
        constexpr f32 kBarClipSpeed = 3.0f;
        constexpr f32 kBarPasses = 0.6867f; // seconds into the clip when the bar passes the wheel
        constexpr f32 kBarTaken = 1.06f;
        constexpr f32 kBarGiven = 1.41f;
        constexpr f32 kBarFrom = 1.90f; // the wheel to the attendant's left, the bar's end ahead
        constexpr f32 kBarAway = 0.43f;
        constexpr f32 kBarHome = 2.014f; // the end's height, wound in and behind its riders
        constexpr f32 kBarHips = 0.814f;
        constexpr f32 kBarDownMetres = 2.3f;
        // A scene of the attendant between two carriers, the shortest one is played in, and how long after
        // the last carrier the scenes go by the clock instead: that carrier's rider is on the lift longer.
        constexpr f64 kDutySeconds = 4.0;
        constexpr f64 kShortDuty = 2.5;
        constexpr f64 kNobodySeconds = 20.0;
        // Two on the mark stand this much further out until their inner arms are off the poles and by the hip.
        constexpr f32 kArmsRoom = 0.14f;
        // At the top their arms open: they slide apart to this far from the middle, in so many seconds.
        constexpr f32 kApartOut = 0.46f;
        constexpr f32 kApartSeconds = 0.55f;
        // Off a chair they get up as they go: slower, or the skis swing round at once.
        constexpr f32 kChairApartSeconds = 0.7f;
        // People waiting by a station stand in this ring, or in the narrower one by a plain junction.
        constexpr f32 kRingInner = 5.0f;
        constexpr f32 kRingOuter = kBesideMetres;
        constexpr f32 kJunctionInner = 2.0f;
        constexpr f32 kJunctionOuter = 6.0f;
        constexpr u32 kPlaceTries = 12;

        [[nodiscard]] u64 Mix(u64 value)
        {
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        [[nodiscard]] Waypoint Snow(f32 x, f32 z)
        {
            return { { x, 0.0f, z }, 0.0f };
        }

        [[nodiscard]] Waypoint Built(f32 x, f32 y, f32 z)
        {
            return { { x, y, z }, 1.0f };
        }

        // On the polyline itself, corners sharp.
        [[nodiscard]] Waypoint OnLine(const Way& way, f32 distance)
        {
            if (way.Count == 0)
                return {};
            distance = std::clamp(distance, 0.0f, way.Length());
            u32 next = 1;
            while (next + 1 < way.Count && way.Along[next] < distance)
                ++next;
            if (way.Count == 1)
                return way.Points[0];
            const f32 span = way.Along[next] - way.Along[next - 1];
            const f32 f = span > 0.0f ? (distance - way.Along[next - 1]) / span : 0.0f;
            return { glm::mix(way.Points[next - 1].At, way.Points[next].At, f), glm::mix(way.Points[next - 1].Floor, way.Points[next].Floor, f) };
        }

        [[nodiscard]] f32 WaveDelay(u32 behind)
        {
            return std::min(kWaveMost, kWavePerPlace * static_cast<f32>(behind));
        }

        // How the queue widens at its `ahead`-th place: 0 the head's files, 1 all four.
        [[nodiscard]] f32 Widened(f32 ahead)
        {
            return Ease((ahead - kWidenFrom) / (kWidenTo - kWidenFrom));
        }
    } // namespace

    f32 Ease(f32 x)
    {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    f32 MixAngle(f32 from, f32 to, f32 weight)
    {
        return from + std::remainder(to - from, kTwoPi) * weight;
    }

    f32 Steadily(f32 x)
    {
        constexpr f32 ramp = 1.0f - 1.0f / kSteadyPeak;
        x = std::clamp(x, 0.0f, 1.0f);
        const f32 end = std::min(x, 1.0f - x); // to the nearer one
        const f32 gone = kSteadyPeak * (end < ramp ? 0.5f * end * end / ramp : end - 0.5f * ramp);
        return x < 0.5f ? gone : 1.0f - gone;
    }

    f32 WayTo(f32 way, f32 share)
    {
        const f32 part = std::floor(way * static_cast<f32>(kWays)) / static_cast<f32>(kWays);
        return part + (way - part) * share;
    }

    f32 Unit(u64 id, u64 salt)
    {
        return static_cast<f32>(Mix(id ^ (salt * 0xD6E8FEB86659FD93ull)) >> 40) / static_cast<f32>(1ull << 24);
    }

    f32 LeanOf(f32 rise, f32 upright)
    {
        constexpr f32 most = 0.16f; // 9 degrees: ankles and knees take the rest
        const f32 slope = std::atan(rise);
        return glm::mix(slope, std::clamp(slope, -most, most), std::clamp(upright, 0.0f, 1.0f));
    }

    f32 UprightOnTow(f32 up, f32 left)
    {
        constexpr f32 metres = 4.0f;
        return 1.0f - Ease(std::min(up, left) / metres);
    }

    Kind KindOf(const Lifts::Machine& machine)
    {
        return machine.Aerial ? Kind::Chair : machine.CarrierCapacity > 1 ? Kind::TBar
                                                                          : Kind::RopeTow;
    }

    void Way::Add(const Waypoint& point)
    {
        OLO_CORE_ASSERT(Count < Points.size(), "A way has at most sixteen points");
        if (Count >= Points.size())
            return;
        Along[Count] = Count ? Along[Count - 1] + glm::distance(Points[Count - 1].At, point.At) : 0.0f;
        Points[Count++] = point;
    }

    Stance Way::At(f32 distance, f32 radius) const
    {
        const f32 length = Length();
        distance = std::clamp(distance, 0.0f, length);
        // Between the points this far to either side; none left at the ends.
        const f32 reach = std::min({ radius, distance, length - distance });
        const Waypoint back = OnLine(*this, distance - reach);
        const Waypoint front = OnLine(*this, distance + reach);
        Stance out;
        out.At = 0.5f * (back.At + front.At);
        out.Floor = 0.5f * (back.Floor + front.Floor);
        const f32 step = std::max(reach, 0.05f);
        const glm::vec3 heading = OnLine(*this, distance + step).At - OnLine(*this, distance - step).At;
        const glm::vec2 level(heading.x, heading.z);
        if (const f32 run = glm::length(level); run > 1e-4f)
        {
            out.Yaw = std::atan2(heading.x, heading.z);
            // By the way gone: in a bend the line across it is shorter, and would make the ramp steeper than it is.
            const f32 gone = std::min(distance + step, length) - std::max(distance - step, 0.0f);
            const f32 flat = std::sqrt(std::max(gone * gone - heading.y * heading.y, 1e-6f));
            out.Slope = level * (heading.y / (run * flat));
        }
        return out;
    }

    Valley PlanValley(const Lifts::Machine& machine, f32 halfGauge)
    {
        Valley plan;
        plan.Type = KindOf(machine);
        plan.Seats = std::max(machine.CarrierCapacity, 1u);
        plan.RopeSpeed = std::max(static_cast<f32>(machine.RopeSpeedMm) * 0.001f, 0.1f);
        plan.HalfGauge = halfGauge;
        plan.HeadSpread = plan.Seats > 1 ? 0.35f : 0.0f;
        const f32 g = halfGauge;
        switch (plan.Type)
        {
            case Kind::TBar:
                // Past the hut's door step, between the wheel and the portal's leg.
                plan.CarrierForward = 0.16f; // the bar behind the hips, not in them
                plan.TakeSeconds = 1.2f;
                plan.Mark = { g, 0.0f, g + 0.8f };
                plan.Queue.Add(Snow(g + 0.25f, -1.2f));
                plan.Queue.Add(Snow(g + 0.60f, -2.4f));
                plan.Queue.Add(Snow(g + 1.10f, -3.6f));
                plan.Queue.Add(Snow(g + 2.10f, -6.5f));
                plan.Queue.Add(Snow(g + 2.10f, -400.0f));
                plan.Path.Add(Snow(g + 0.25f, -1.2f));
                plan.Path.Add(Snow(g + 0.20f, 0.6f));
                plan.Path.Add(Snow(g + 0.85f, g + 0.6f));
                plan.Attendant = { g - 0.95f, 0.0f, g + 0.4f };
                plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                plan.Footprint = { -3.2f, -5.4f, 3.2f, 3.8f };
                break;
            case Kind::RopeTow:
                // Between the wheel and the planks.
                plan.CarrierForward = -0.26f;
                plan.TakeSeconds = 1.0f;
                // The rope takes somebody every six seconds: not up to the mark before the one before has gone, and a
                // ski's length more (#2377).
                plan.BesideBefore = 2.7f;
                plan.StepInFrom = 2.6f;
                plan.StepInTo = 1.0f;
                plan.Mark = { g, 0.0f, 2.2f };
                plan.Queue.Add(Snow(g + 0.42f, -1.4f));
                plan.Queue.Add(Snow(g + 0.60f, -3.2f));
                plan.Queue.Add(Snow(g + 1.90f, -6.5f));
                plan.Queue.Add(Snow(g + 1.90f, -400.0f));
                plan.Path.Add(Snow(g + 0.42f, -1.4f));
                plan.Path.Add(Snow(g + 0.42f, 1.2f));
                plan.Path.Add(Snow(g + 1.05f, 2.6f));
                plan.Attendant = { g - 0.75f, 0.0f, 2.5f };
                plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                plan.Footprint = { -2.4f, -3.9f, 1.9f, 1.7f };
                break;
            case Kind::Chair:
                plan.CarrierForward = 0.12f; // on the slats of the chair as it hangs with somebody in it, the head clear of the hanger
                plan.TakeSeconds = 0.8f;
                if (plan.Seats > 1)
                {
                    // In at the side door, up a ramp of packed snow to the deck (#2332: guests keep their skis on, so there
                    // are no steps), out through the open front.
                    plan.Mark = { g, 1.06f, 2.3f };
                    plan.MarkFloor = 1.0f;
                    // A ski's length before the ramp, or the tips of who waits there are in it.
                    plan.Queue.Add(Snow(5.3f, -1.6f));
                    plan.Queue.Add(Snow(6.4f, -5.0f));
                    plan.Queue.Add(Snow(6.4f, -400.0f));
                    plan.Path.Add(Snow(5.3f, -1.6f));
                    plan.Path.Add(Snow(5.05f, -0.55f));
                    plan.Path.Add(Built(4.85f, 0.20f, 0.5f));
                    plan.Path.Add(Built(4.2f, 0.38f, 0.73f));
                    plan.Path.Add(Built(3.4f, 0.59f, 0.73f));
                    plan.Path.Add(Built(2.6f, 0.80f, 0.80f));
                    plan.Path.Add(Built(2.6f, 0.99f, 1.50f));
                    plan.Path.Add(Built(2.75f, 1.06f, 2.10f));
                    plan.Attendant = { 1.25f, 1.06f, 3.0f };
                    plan.AttendantFloor = 1.0f;
                    plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                    plan.Footprint = { -3.8f, -3.8f, 4.3f, 3.8f };
                    plan.Ramp = { 4.3f, -0.2f, 5.7f, 2.1f };
                }
                else
                {
                    // Round to the front edge, up a ramp of packed snow.
                    plan.Mark = { g, 0.62f, 2.5f };
                    plan.MarkFloor = 1.0f;
                    plan.Queue.Add(Snow(3.3f, 5.0f));
                    plan.Queue.Add(Snow(3.6f, 2.0f));
                    plan.Queue.Add(Snow(4.4f, -3.0f));
                    plan.Queue.Add(Snow(4.4f, -400.0f));
                    plan.Path.Add(Snow(3.3f, 5.0f));
                    plan.Path.Add(Snow(2.8f, 5.07f)); // level as far as the skis of those in the queue reach
                    plan.Path.Add(Built(1.9f, 0.30f, 5.2f));
                    plan.Path.Add(Built(1.75f, 0.60f, 4.1f));
                    plan.Path.Add(Built(1.85f, 0.62f, 2.7f));
                    plan.Attendant = { 0.45f, 0.62f, 3.3f };
                    plan.AttendantFloor = 1.0f;
                    plan.AttendantYaw = 0.5f * std::numbers::pi_v<f32>;
                    plan.Footprint = { -6.4f, -2.9f, 2.4f, 4.9f };
                    plan.Ramp = { 0.2f, 4.1f, 2.65f, 6.6f };
                }
                break;
        }
        return plan;
    }

    namespace
    {
        [[nodiscard]] f32 PointToSegmentDistSq(glm::vec2 p, glm::vec2 a, glm::vec2 b)
        {
            const glm::vec2 ab = b - a;
            const f32 len2 = glm::dot(ab, ab);
            const f32 t = len2 > 1e-8f ? std::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
            const glm::vec2 d = p - (a + t * ab);
            return glm::dot(d, d);
        }

        [[nodiscard]] f32 SegmentToSegmentDistSq(glm::vec2 p0, glm::vec2 p1, glm::vec2 q0, glm::vec2 q1)
        {
            const auto side = [](glm::vec2 a, glm::vec2 b, glm::vec2 at)
            { return (b.x - a.x) * (at.y - a.y) - (b.y - a.y) * (at.x - a.x); };
            // Each one's ends on both sides of the other: they cross. Otherwise one of the four ends is the nearest.
            if (side(p0, p1, q0) * side(p0, p1, q1) < 0.0f && side(q0, q1, p0) * side(q0, q1, p1) < 0.0f)
                return 0.0f;
            return std::min({ PointToSegmentDistSq(p0, q0, q1), PointToSegmentDistSq(p1, q0, q1), PointToSegmentDistSq(q0, p0, p1), PointToSegmentDistSq(q1, p0, p1) });
        }
    } // namespace

    bool KeepOut::Contains(glm::vec2 point, f32 margin) const
    {
        const f32 r = HalfWidth + margin;
        if (r <= 0.0f || PointToSegmentDistSq(point, A, B) >= r * r)
            return false;
        // As much room before a square end as beside it.
        const glm::vec2 along = B - A;
        const f32 before = margin * glm::length(along);
        return !(SquareA && glm::dot(point - A, along) < -before) && !(SquareB && glm::dot(point - B, along) > before);
    }

    bool KeepOut::Crosses(glm::vec2 from, glm::vec2 to, f32 margin) const
    {
        const f32 r = HalfWidth + margin;
        if (r <= 0.0f || SegmentToSegmentDistSq(from, to, A, B) >= r * r)
            return false;
        // Only the part of the way that is between the square ends counts.
        const glm::vec2 along = B - A;
        const f32 before = margin * glm::length(along);
        const auto clip = [&](glm::vec2 end, f32 sign)
        {
            const f32 a = sign * glm::dot(from - end, along) + before, b = sign * glm::dot(to - end, along) + before;
            if (a < 0.0f && b < 0.0f)
                return false;
            if (a < 0.0f)
                from = glm::mix(from, to, a / (a - b));
            else if (b < 0.0f)
                to = glm::mix(from, to, a / (a - b));
            return true;
        };
        if ((SquareA && !clip(A, 1.0f)) || (SquareB && !clip(B, -1.0f)))
            return false;
        return SegmentToSegmentDistSq(from, to, A, B) < r * r;
    }

    namespace
    {
        // KeepOuts with the box each reaches, asked for many short ways: most are nowhere near.
        struct Nearby
        {
            struct Box
            {
                glm::vec2 Low, High;
                f32 HalfWidth;
                bool Road;
            };
            std::vector<KeepOut> All;
            std::vector<Box> Boxes;
            // Which of them reach into each square of the ground around the station; what lies outside belongs to the outermost.
            static constexpr i32 kSquares = 32;
            static constexpr f32 kSquare = 12.0f;
            std::array<std::vector<u32>, static_cast<sizet>(kSquares* kSquares)> Squares;

            // Calls fn(index) for those near the rectangle, some of them more than once, until it says true.
            template<typename Fn>
            [[nodiscard]] static bool AnySquare(glm::vec2 low, glm::vec2 high, const Fn& fn)
            {
                const auto square = [](f32 at)
                { return static_cast<i32>(std::clamp(std::floor(at / kSquare) + 0.5f * static_cast<f32>(kSquares), 0.0f, static_cast<f32>(kSquares - 1))); };
                const i32 right = square(high.x), top = square(high.y);
                for (i32 y = square(low.y); y <= top; ++y)
                {
                    for (i32 x = square(low.x); x <= right; ++x)
                    {
                        if (fn(static_cast<sizet>(y * kSquares + x)))
                            return true;
                    }
                }
                return false;
            }

            void Add(const KeepOut& one)
            {
                All.push_back(one);
                const Box box{ glm::min(one.A, one.B) - one.HalfWidth, glm::max(one.A, one.B) + one.HalfWidth, one.HalfWidth, one.Road };
                (void)AnySquare(box.Low, box.High, [&](sizet square)
                                {
                    Squares[square].push_back(static_cast<u32>(Boxes.size()));
                    return false; });
                Boxes.push_back(box);
            }
            // Whether one of them for which `counts(box)` is true crosses the way.
            template<typename Counts>
            [[nodiscard]] bool Crosses(glm::vec2 from, glm::vec2 to, f32 margin, const Counts& counts) const
            {
                const glm::vec2 low = glm::min(from, to) - margin, high = glm::max(from, to) + margin;
                return AnySquare(low, high, [&](sizet square)
                                 { return std::ranges::any_of(Squares[square], [&](u32 i)
                                                              {
                    const Box& box = Boxes[i];
                    return box.Low.x <= high.x && box.High.x >= low.x && box.Low.y <= high.y && box.High.y >= low.y && counts(box) && All[i].Crosses(from, to, margin); }); });
            }
            [[nodiscard]] bool Contains(glm::vec2 at, f32 margin) const
            {
                return AnySquare(at - margin, at + margin, [&](sizet square)
                                 { return std::ranges::any_of(Squares[square], [&](u32 i)
                                                              {
                    const Box& box = Boxes[i];
                    return at.x >= box.Low.x - margin && at.x <= box.High.x + margin && at.y >= box.Low.y - margin && at.y <= box.High.y + margin && All[i].Contains(at, margin); }); });
            }
        };

        constexpr f32 kFarthest = 60.0f; // metres to a side: nobody looks for the end of the queue farther away
        constexpr f32 kLongest = 140.0f; // of a queue that goes straight back, some 350 people: more stand near its end (WaitNearby)
        // How far from the station FitQueue looks at what is in the way.
        [[nodiscard]] f32 FitReach(f32 room)
        {
            return std::max(room + kFarthest, kLongest + 20.0f);
        }
    } // namespace

    void FitQueue(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut, std::span<const KeepOut> better, f32 room)
    {
        plan.Cramped = false;
        plan.Ends = false;
        plan.Tightness = 1.0f;
        plan.CornerCount = 0;
        plan.Nearby.Reset();
        if ((keepOut.empty() && better.empty()) || plan.Queue.Count < 2)
            return;

        // Everything in the station's own frame, and only what the queue can reach.
        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f);
        const glm::vec2 right(ahead.y, -ahead.x);
        const auto toLocal = [&](glm::vec2 at)
        { return glm::vec2(glm::dot(at - origin, right), glm::dot(at - origin, ahead)); };
        Nearby around, feet;
        const auto gather = [&](std::span<const KeepOut> all, f32 within, Nearby& out)
        {
            for (const KeepOut& one : all)
            {
                KeepOut local = one;
                local.A = toLocal(one.A);
                local.B = toLocal(one.B);
                if (PointToSegmentDistSq(glm::vec2(0.0f), local.A, local.B) < std::pow(within + one.HalfWidth, 2.0f))
                    out.Add(local);
            }
        };
        gather(keepOut, FitReach(room), around);
        gather(better, room + kFarthest, feet);

        // The way out of the station stays; only the last piece, straight back, is laid again.
        const Way whole = plan.Queue;
        const u32 head = whole.Count - 1;
        const glm::vec2 from(whole.Points[head - 1].At.x, whole.Points[head - 1].At.z);
        const Area station{ glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), plan.Footprint };
        const Area heap{ glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), plan.Ramp };
        const Area track{ glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), { -plan.HalfGauge - 1.0f, 0.0f, plan.HalfGauge + 1.5f, 60.0f } };

        bool roadsOnly = false;
        f32 half = 0.0f;
        const auto free = [&](glm::vec2 a, glm::vec2 b)
        {
            // Straight back from the head is as the station was laid out.
            const bool laid = std::abs(a.x - from.x) < 0.01f && std::abs(b.x - from.x) < 0.01f && std::max(a.y, b.y) < from.y + 0.01f;
            return (laid || (!station.Crosses(a, b, half) && !(plan.Ramp.z > plan.Ramp.x && heap.Crosses(a, b, half)) && !track.Crosses(a, b, half))) &&
                   !around.Crosses(a, b, half, [&](const Nearby::Box& one)
                                   { return one.Road || !roadsOnly; });
        };
        // How many metres from `at` are free that way, up to `most`.
        const auto reach = [&](glm::vec2 at, glm::vec2 way, f32 most)
        {
            if (free(at, at + most * way))
                return most;
            f32 low = 0.0f, high = most;
            while (high - low > 0.25f)
                (free(at, at + 0.5f * (low + high) * way) ? low : high) = 0.5f * (low + high);
            return low;
        };
        const glm::vec2 back(0.0f, -1.0f);
        constexpr f32 kLongestLane = 30.0f;
        constexpr f32 kShortestLane = 4.0f;
        constexpr sizet kMostCornersOfQueue = 11;

        struct Lanes
        {
            std::array<glm::vec2, kMostCornersOfQueue> At{};
            sizet Count = 0;
            f32 Length = 0.0f;
            f32 InTheWay = 0.0f; // metres of it on `better`
        };
        const auto inTheWay = [&](glm::vec2 a, glm::vec2 b)
        {
            if (feet.All.empty())
                return 0.0f;
            const f32 length = glm::distance(a, b);
            const i32 steps = static_cast<i32>(std::ceil(length));
            i32 on = 0;
            for (i32 i = 0; i < steps; ++i)
            {
                const glm::vec2 at = glm::mix(a, b, (static_cast<f32>(i) + 0.5f) / static_cast<f32>(steps));
                on += feet.Contains(at, half);
            }
            return steps > 0 ? length * static_cast<f32>(on) / static_cast<f32>(steps) : 0.0f;
        };
        // A lane more, and before it a corner, where few stand.
        const auto extend = [](Lanes& lanes, glm::vec2 last, glm::vec2 to)
        {
            if (lanes.Count > 0)
                lanes.Length -= 2.0f * kLaneCorner - kCornerHolds;
            lanes.At[lanes.Count++] = to;
            lanes.Length += glm::distance(last, to);
        };
        constexpr f32 kCornerCosts = 1.5f;
        // From `at` in lanes along `way`, each next one `gap` further to `aside`, until there is enough.
        // Nothing where that cannot be worth more than `worth`: every further corner costs the same.
        const auto fold = [&](Lanes lanes, glm::vec2 at, glm::vec2 way, glm::vec2 aside, f32 gap, f32 needs, f32 worth) -> Lanes
        {
            while (lanes.Length < needs && lanes.Count + 2 <= lanes.At.size())
            {
                if (needs - kCornerCosts * static_cast<f32>(lanes.Count + 1) <= worth && lanes.Length - kCornerCosts * static_cast<f32>(lanes.Count) <= worth)
                    return {};
                const f32 lane = reach(at, way, std::min(kLongestLane, needs - lanes.Length));
                if (lane < kShortestLane)
                    break;
                extend(lanes, at, at + lane * way);
                at += lane * way;
                if (lanes.Length >= needs || lanes.Count + 2 > lanes.At.size())
                    break;
                // The next lane is as long as this one where it can be, and begins where both have room.
                f32 less = 0.0f;
                while (less < lane && !(free(at - less * way, at - less * way + gap * aside) && reach(at - less * way + gap * aside, -way, kShortestLane) >= kShortestLane))
                    less += 1.0f;
                if (less >= lane - kShortestLane)
                    break;
                at -= less * way;
                lanes.At[lanes.Count - 1] = at;
                lanes.Length -= less;
                extend(lanes, at, at + gap * aside);
                at += gap * aside;
                way = -way;
            }
            return lanes;
        };

        constexpr f32 kEnough = 0.98f;
        // Right behind the station a piste that ends there cannot be avoided.
        constexpr f32 kCannotHelp = 3.0f;
        // Enough room first, then the foot of no piste, then few corners.
        const auto worthOf = [&](const Lanes& lanes, f32 needs)
        { return std::min(lanes.Length, needs) - lanes.InTheWay - kCornerCosts * static_cast<f32>(lanes.Count); };
        const auto search = [&](f32 tightness, f32 needs) -> Lanes
        {
            half = (1.5f * kFileWidth + kRowAside + 0.35f) * tightness;
            const f32 gap = 2.0f * half + 0.7f;
            const f32 depth = reach(from, back, needs);
            Lanes best;
            f32 bestWorth = 0.0f;
            const auto offer = [&](Lanes lanes)
            {
                f32 worth = worthOf(lanes, needs);
                if (lanes.Count == 0 || worth <= bestWorth)
                    return;
                glm::vec2 last = from;
                for (const glm::vec2 at : std::span(lanes.At).first(lanes.Count))
                {
                    lanes.InTheWay += inTheWay(last, at);
                    last = at;
                }
                if (worth = worthOf(lanes, needs); worth > bestWorth)
                {
                    best = lanes;
                    bestWorth = worth;
                }
            };
            // Along and across the lift, and only where that is not enough along what is there: a few degrees decide whether
            // a lane fits between a piste's end and the station.
            for (const f32 tilt : { 0.0f, 0.2f, -0.2f, 0.4f, -0.4f, 0.6f, -0.6f })
            {
                if (best.Length >= kEnough * needs && best.InTheWay <= kCannotHelp)
                    break;
                const glm::vec2 behind(std::sin(tilt), -std::cos(tilt));
                for (const f32 side : { 1.0f, -1.0f })
                {
                    const glm::vec2 aside = side * glm::vec2(-behind.y, behind.x);
                    // Straight back as far as it goes, and up and down beside that.
                    if (tilt == 0.0f)
                        offer(fold({}, from, back, aside, gap, needs, bestWorth));
                    // Or aside first, past what is there, and then up and down.
                    for (f32 first = 0.0f; first <= std::min(depth, 24.0f); first += first < 4.0f ? 0.5f : 2.0f)
                    {
                        const glm::vec2 turn = from + first * back;
                        Lanes begun;
                        if (first > 0.0f)
                            extend(begun, from, turn);
                        // Up and down the lanes across: one behind the other.
                        offer(fold(begun, turn, aside, behind, gap, needs, bestWorth));
                        const f32 most = reach(turn, aside, kFarthest);
                        for (f32 out = gap; out <= most; out += 4.0f)
                        {
                            Lanes beside = begun;
                            extend(beside, turn, turn + out * aside);
                            offer(fold(beside, turn + out * aside, behind, aside, gap, needs, bestWorth));
                        }
                    }
                }
            }
            return best;
        };

        half = 1.5f * kFileWidth + kRowAside + 0.35f;
        Lanes straight;
        if (free(from, from + room * back))
        {
            extend(straight, from, from + room * back);
            straight.InTheWay = inTheWay(from, from + room * back);
        }
        // As far as it is free, and nobody past that.
        const auto goStraight = [&]
        {
            const f32 most = std::min(kLongest, whole.Points[head].At.z < from.y ? from.y - whole.Points[head].At.z : room);
            const f32 length = reach(from, back, most);
            Way queue;
            for (u32 i = 0; i < head; ++i)
                queue.Add(whole.Points[i]);
            queue.Add(Snow(from.x, from.y - length));
            plan.Queue = queue;
            plan.Ends = true;
        };
        if (straight.Count > 0 && straight.InTheWay <= kCannotHelp)
            return goStraight();
        Lanes lanes = search(1.0f, room);
        half = 1.5f * kFileWidth + kRowAside + 0.35f;
        if (straight.Count > 0 && (lanes.Length < kEnough * room || worthOf(straight, room) >= worthOf(lanes, room)))
            return goStraight();
        if (lanes.Length < kEnough * room)
        {
            constexpr f32 kTight = 0.72f;
            plan.Cramped = true;
            plan.Tightness = kTight;
            lanes = search(kTight, kTight * room);
            if (lanes.Length < kEnough * kTight * room)
            {
                roadsOnly = true;
                if (const Lanes over = search(kTight, kTight * room); over.Length > lanes.Length)
                    lanes = over;
            }
        }
        if (lanes.Count == 0)
            return; // the station itself stands on the road: nothing that could be done for its queue
        Way queue;
        for (u32 i = 0; i < head; ++i)
            queue.Add(whole.Points[i]);
        for (const glm::vec2 at : std::span(lanes.At).first(lanes.Count))
            queue.Add(Snow(at.x, at.y));
        plan.Queue = queue;
        plan.Head = head;
        plan.Ends = true;
        // Once, and not for everybody who stands in it in every picture.
        const auto direction = [&](u32 i)
        { return glm::normalize(queue.Points[i + 1].At - queue.Points[i].At); };
        f32 ends = 0.0f; // of the last corner
        for (u32 i = std::max(head, 2u) - 1; i + 1 < queue.Count; ++i)
        {
            const f32 straight = glm::dot(direction(i - 1), direction(i));
            if (straight > 0.9f)
                continue;
            // The innermost file comes back over its own ground for this long: the more, the sharper the corner.
            const f32 inner = (1.5f * kFileWidth + kRowAside + 0.3f) * plan.Tightness * std::sqrt((1.0f - straight) / std::max(1.0f + straight, 0.05f)) + 0.4f;
            const f32 reaches = std::max(kLaneCorner, inner);
            const f32 begins = std::max(queue.Along[i] - reaches, ends);
            ends = queue.Along[i] + reaches;
            plan.Corners[plan.CornerCount++] = { begins, ends };
        }
    }

    static f32 PastCorners(const Valley& plan, f32 distance);

    namespace
    {
        constexpr f32 kGroupRound = 1.2f;    // from the middle of a loose group to each of its people, who look at each other
        constexpr f32 kGroupMetres = 4.6f;   // from one group to the next: the skis reach out behind them
        constexpr f32 kGroupReach = 2.2f;    // from its middle to the tails of their skis
        constexpr f32 kGroupsWithin = 80.0f; // from the end of the queue
    } // namespace

    void WaitNearby(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut)
    {
        plan.Nearby.Reset();
        if (!plan.Ends)
            return;
        // Half a row before the end: that is how deep one stands.
        const f32 length = plan.Queue.Length() - 0.5f * kFileSpacing * plan.Tightness;
        u32 low = 0, high = kMostInLine;
        while (high - low > 1)
        {
            const u32 middle = (low + high) / 2;
            (PastCorners(plan, QueueDistance(plan, static_cast<f32>(middle))) <= length ? low : high) = middle;
        }
        plan.Holds = low;
        if (high == kMostInLine)
            return;

        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        const auto toLocal = [&](glm::vec2 at)
        { return glm::vec2(glm::dot(at - origin, right), glm::dot(at - origin, ahead)); };
        const glm::vec3& last = plan.Queue.Points[plan.Queue.Count - 1].At;
        const glm::vec2 end(last.x, last.z);
        Nearby around;
        for (const KeepOut& one : keepOut)
        {
            KeepOut local = one;
            local.A = toLocal(one.A);
            local.B = toLocal(one.B);
            if (PointToSegmentDistSq(end, local.A, local.B) < std::pow(kGroupsWithin + kGroupReach + one.HalfWidth, 2.0f))
                around.Add(local);
        }
        // The lift itself, those who go up with it and the queue.
        const Area self{ glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), glm::vec4(0.0f) };
        for (const glm::vec4& bounds : { plan.Footprint, plan.Ramp, glm::vec4(-plan.HalfGauge - 1.0f, 0.0f, plan.HalfGauge + 1.5f, 120.0f) })
        {
            if (bounds.z > bounds.x && bounds.w > bounds.y)
                around.Add(Solid({ self.Origin, self.Forward, bounds }));
        }
        const f32 half = (1.5f * kFileWidth + kRowAside + 0.35f) * plan.Tightness;
        for (u32 i = 1; i < plan.Queue.Count; ++i)
        {
            const glm::vec3 &a = plan.Queue.Points[i - 1].At, &b = plan.Queue.Points[i].At;
            around.Add({ { a.x, a.z }, { b.x, b.z }, half, false, false, true });
        }

        // Every place for a group, the nearest first.
        const u32 groups = (kMostInLine - plan.Holds + kLooseGroup - 1) / kLooseGroup;
        std::vector<std::pair<f32, glm::vec2>> cells;
        const i32 reach = static_cast<i32>(kGroupsWithin / kGroupMetres);
        for (i32 across = -reach; across <= reach; ++across)
        {
            for (i32 along = -reach; along <= reach; ++along)
            {
                const glm::vec2 offset = kGroupMetres * glm::vec2(static_cast<f32>(across) + (along % 2 == 0 ? 0.0f : 0.5f), 0.87f * static_cast<f32>(along));
                if (const f32 away = glm::length(offset); away < kGroupsWithin)
                    cells.emplace_back(away, end + offset);
            }
        }
        std::ranges::stable_sort(cells, {}, &std::pair<f32, glm::vec2>::first);
        std::vector<glm::vec2> free;
        for (const auto& cell : cells)
        {
            // Somewhat more than needed: some of them are out of the way.
            if (free.size() >= groups + 60)
                break;
            if (!around.Contains(cell.second, kGroupReach))
                free.push_back(cell.second);
        }
        // From one to the nearest next one, and over nothing that is built: with every place that comes free they all move on
        // by one. A place left behind comes in between two it is near to, so that nobody has far to go.
        const auto wayTo = [&](glm::vec2 a, glm::vec2 b)
        {
            const bool built = around.Crosses(a, b, 0.0f, [&](const Nearby::Box& one)
                                              { return one.Road && one.HalfWidth > half; });
            return glm::distance(a, b) + (built ? 200.0f : 0.0f);
        };
        std::vector<glm::vec2> chain{ end };
        while (chain.size() <= groups && !free.empty())
        {
            sizet next = 0;
            f32 least = std::numeric_limits<f32>::max();
            for (sizet i = 0; i < free.size(); ++i)
            {
                const f32 behind = 0.5f * glm::distance(end, free[i]);
                if (glm::distance(chain.back(), free[i]) + behind >= least)
                    continue;
                if (const f32 cost = wayTo(chain.back(), free[i]) + behind; cost < least)
                {
                    least = cost;
                    next = i;
                }
            }
            sizet place = chain.size();
            if (wayTo(chain.back(), free[next]) > 1.3f * kGroupMetres)
            {
                f32 farther = 2.1f * kGroupMetres;
                for (sizet i = 0; i < free.size(); ++i)
                {
                    for (sizet at = 1; at < chain.size(); ++at)
                    {
                        if (std::max(glm::distance(chain[at - 1], free[i]), glm::distance(free[i], chain[at])) >= farther)
                            continue;
                        if (const f32 way = std::max(wayTo(chain[at - 1], free[i]), wayTo(free[i], chain[at])); way < farther)
                        {
                            farther = way;
                            next = i;
                            place = at;
                        }
                    }
                }
            }
            chain.insert(chain.begin() + static_cast<std::ptrdiff_t>(place), free[next]);
            free.erase(free.begin() + static_cast<std::ptrdiff_t>(next));
        }
        for (sizet group = 1; group < chain.size(); ++group)
        {
            const glm::vec2 middle = chain[group];
            // The first of them stands nearest to those before.
            const glm::vec2 towards = chain[group - 1] - middle;
            const f32 turn = std::atan2(towards.x, towards.y);
            for (u32 person = 0; person < kLooseGroup; ++person)
            {
                const f32 angle = turn + kTwoPi * static_cast<f32>(person) / static_cast<f32>(kLooseGroup);
                const glm::vec2 at = middle + kGroupRound * glm::vec2(std::sin(angle), std::cos(angle));
                plan.Nearby.Add({ at.x, at.y, std::remainder(angle + std::numbers::pi_v<f32>, kTwoPi) });
            }
        }
    }

    namespace
    {
        // A number that goes by all the values put into it, in their order.
        struct Digest
        {
            u64 Value = 0x9E3779B97F4A7C15ull;

            void Add(u64 value)
            {
                Value = (Value ^ value) * 0xBF58476D1CE4E5B9ull;
                Value ^= Value >> 29;
            }
            void Add(glm::vec2 value)
            {
                Add((static_cast<u64>(std::bit_cast<u32>(value.x)) << 32) | std::bit_cast<u32>(value.y));
            }
            void Add(const glm::vec4& value)
            {
                Add(glm::vec2(value.x, value.y));
                Add(glm::vec2(value.z, value.w));
            }
            void Add(const KeepOut& one)
            {
                Add(one.A);
                Add(one.B);
                Add(glm::vec2(one.HalfWidth, static_cast<f32>((one.SquareA ? 1 : 0) + (one.SquareB ? 2 : 0) + (one.Road ? 4 : 0))));
            }
            void Near(std::span<const KeepOut> all, glm::vec2 middle, f32 within)
            {
                constexpr f32 kRounding = 0.5f; // the other looks in the station's frame
                for (const KeepOut& one : all)
                {
                    if (PointToSegmentDistSq(middle, one.A, one.B) < std::pow(within + one.HalfWidth + kRounding, 2.0f))
                        Add(one);
                }
                Add(0ull);
            }
            void Station(const Valley& plan, glm::vec2 origin, glm::vec2 forward)
            {
                Add(origin);
                Add(forward);
                Add(plan.Footprint);
                Add(plan.Ramp);
                Add(glm::vec2(plan.HalfGauge, static_cast<f32>(plan.Seats)));
                for (const Waypoint& point : std::span(plan.Queue.Points).first(plan.Queue.Count))
                    Add(glm::vec2(point.At.x, point.At.z));
            }
        };
    } // namespace

    u64 FitKey(const Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut, std::span<const KeepOut> better, f32 room)
    {
        Digest digest;
        digest.Station(plan, origin, forward);
        digest.Near(keepOut, origin, FitReach(room));
        digest.Near(better, origin, room + kFarthest);
        digest.Add(glm::vec2(room, keepOut.empty() && better.empty() ? 1.0f : 0.0f));
        return digest.Value;
    }

    u64 WaitKey(const Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const KeepOut> keepOut)
    {
        Digest digest;
        digest.Station(plan, origin, forward);
        digest.Add(glm::vec2(plan.Tightness, plan.Ends ? 1.0f : 0.0f));
        for (const glm::vec2 corner : std::span(plan.Corners).first(plan.CornerCount))
            digest.Add(corner);
        if (!plan.Ends || plan.Queue.Count == 0)
            return digest.Value;
        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        const glm::vec3& last = plan.Queue.Points[plan.Queue.Count - 1].At;
        digest.Near(keepOut, origin + last.x * right + last.z * ahead, kGroupsWithin + kGroupReach);
        return digest.Value;
    }

    void TakeQueue(Valley& plan, const Valley& laid)
    {
        plan.Queue = laid.Queue;
        plan.Tightness = laid.Tightness;
        plan.Cramped = laid.Cramped;
        plan.Head = laid.Head;
        plan.Ends = laid.Ends;
        plan.Nearby = laid.Nearby;
        plan.Holds = laid.Holds;
        plan.Houses = laid.Houses;
        plan.HouseCount = laid.HouseCount;
        plan.Corners = laid.Corners;
        plan.CornerCount = laid.CornerCount;
    }

    void AddNearby(const Valley& plan, glm::vec2 origin, glm::vec2 forward, u32 most, TArray<KeepOut>& out)
    {
        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        for (u32 i = 0; i < std::min(most, static_cast<u32>(plan.Nearby.Num())); i += kLooseGroup)
        {
            const glm::vec3& one = plan.Nearby[static_cast<i32>(i)];
            const glm::vec2 middle = glm::vec2(one.x, one.y) + kGroupRound * glm::vec2(std::sin(one.z), std::cos(one.z));
            const glm::vec2 world = origin + middle.x * right + middle.y * ahead;
            out.Add({ world, world, kGroupReach, false, false, true });
        }
    }

    KeepOut Solid(const Area& area)
    {
        const glm::vec4& bounds = area.Bounds;
        const glm::vec2 size(bounds.z - bounds.x, bounds.w - bounds.y);
        const glm::vec2 ahead = glm::length(area.Forward) > 1e-4f ? glm::normalize(area.Forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        const glm::vec2 middle = 0.5f * glm::vec2(bounds.x + bounds.z, bounds.y + bounds.w);
        const bool deep = size.y >= size.x;
        const glm::vec2 half = deep ? glm::vec2(0.0f, 0.5f * size.y) : glm::vec2(0.5f * size.x, 0.0f);
        const auto toWorld = [&](glm::vec2 at)
        { return area.Origin + at.x * right + at.y * ahead; };
        return { toWorld(middle - half), toWorld(middle + half), 0.5f * std::min(size.x, size.y), true, true, true };
    }

    void KeepHouses(Valley& plan, glm::vec2 origin, glm::vec2 forward, std::span<const Area> buildings)
    {
        plan.HouseCount = 0;
        constexpr f32 kNear = 90.0f; // as far as somebody comes from, or a queue of a hundred metres reaches
        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        const auto turned = [&](glm::vec2 way)
        { return glm::vec2(glm::dot(way, right), glm::dot(way, ahead)); };
        std::vector<std::pair<f32, Area>> nearby;
        for (const Area& one : buildings)
        {
            if (const f32 away = glm::distance(one.Origin, origin); away < kNear)
                nearby.emplace_back(away, Area{ turned(one.Origin - origin), turned(one.Forward), one.Bounds });
        }
        std::ranges::stable_sort(nearby, {}, &std::pair<f32, Area>::first);
        for (const auto& one : std::span(nearby).first(std::min(nearby.size(), plan.Houses.size())))
            plan.Houses[plan.HouseCount++] = one.second;
    }

    namespace
    {
        // The part `bounds` (x0, z0, x1, z1) of a station's frame.
        void AddKeepOut(const glm::vec4& bounds, glm::vec2 origin, glm::vec2 forward, TArray<KeepOut>& out)
        {
            if (bounds.z > bounds.x && bounds.w > bounds.y)
                out.Add(Solid({ origin, forward, bounds }));
        }
    } // namespace

    void AddKeepOuts(const Valley& plan, glm::vec2 origin, glm::vec2 forward, bool laid, TArray<KeepOut>& out)
    {
        AddKeepOut(plan.Footprint, origin, forward, out);
        AddKeepOut(plan.Ramp, origin, forward, out);
        AddKeepOut({ -plan.HalfGauge - 1.0f, 0.0f, plan.HalfGauge + 1.5f, 60.0f }, origin, forward, out);
        const glm::vec2 ahead = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec2(0.0f, 1.0f), right(ahead.y, -ahead.x);
        // One that is laid later still needs its first metres.
        constexpr f32 kQueueHead = 15.0f;
        // All of it where it was laid to an end, else as far as it is to have room.
        f32 left = !laid ? kQueueHead : plan.Ends ? plan.Queue.Length()
                                                  : plan.Queue.Along[plan.Queue.Count - 2] + kQueueRoom;
        const f32 half = (1.5f * kFileWidth + kRowAside + 0.35f) * (laid ? plan.Tightness : 1.0f);
        for (u32 i = 1; i < plan.Queue.Count && left > 0.0f; ++i)
        {
            const glm::vec3 &from = plan.Queue.Points[i - 1].At, &to = plan.Queue.Points[i].At;
            const glm::vec2 a(from.x, from.z), b(to.x, to.z);
            const f32 piece = glm::distance(a, b);
            if (piece < 1e-3f)
                continue;
            const glm::vec2 end = glm::mix(a, b, std::min(left / piece, 1.0f));
            out.Add({ origin + a.x * right + a.y * ahead, origin + end.x * right + end.y * ahead, half, false, false, true });
            left -= piece;
        }
    }

    void AddKeepOuts(const Summit& plan, glm::vec2 origin, glm::vec2 forward, TArray<KeepOut>& out)
    {
        AddKeepOut(plan.Footprint, origin, forward, out);
        AddKeepOut({ -plan.HalfGauge - 1.0f, -40.0f, plan.HalfGauge + 1.0f, 0.0f }, origin, forward, out);
    }

    f32 QueueDistance(const Valley& plan, f32 ahead)
    {
        // Metres a place takes: a file's spacing over the files side by side,
        // summed from the head. x^3 - x^4/2 is the integral of Ease.
        const f32 spacing = kFileSpacing * plan.Tightness;
        const f32 head = spacing / static_cast<f32>(std::clamp(plan.Seats, 1u, 2u));
        const f32 tail = spacing / static_cast<f32>(kFiles);
        constexpr f32 span = kWidenTo - kWidenFrom;
        ahead = std::max(ahead, 0.0f);
        const f32 x = std::clamp((ahead - kWidenFrom) / span, 0.0f, 1.0f);
        const f32 widened = span * (x * x * x - 0.5f * x * x * x * x) + std::max(ahead - kWidenTo, 0.0f);
        return head * ahead + (tail - head) * widened;
    }

    // Where on the way of a folded queue somebody stands who would be `distance` metres back in a straight one. Round the
    // corners there is little room on the inner side: one row stands where otherwise four would.
    static f32 PastCorners(const Valley& plan, f32 distance)
    {
        for (const glm::vec2& corner : std::span(plan.Corners).first(plan.CornerCount))
        {
            const f32 begins = corner.x, metres = corner.y - corner.x, round = kCornerHolds * std::min(metres / (2.0f * kLaneCorner), 1.0f);
            if (distance <= begins)
                break;
            if (distance < begins + round)
                return begins + (distance - begins) * metres / round;
            distance += metres - round;
        }
        return distance;
    }

    static Stance InQueue(const Valley& plan, u64 ordinal, f32 ahead, glm::vec2 look);

    Stance QueuePlace(const Valley& plan, u64 ordinal, f32 ahead, glm::vec2 look)
    {
        const f32 past = ahead - static_cast<f32>(plan.Holds);
        if (past <= 0.0f || plan.Nearby.IsEmpty())
            return InQueue(plan, ordinal, ahead, look);
        // No place in the queue yet: one of those nearby, and on from there to the next one as the queue moves up.
        const u32 before = static_cast<u32>(past), places = static_cast<u32>(plan.Nearby.Num());
        const auto place = [&](u32 number) -> Stance
        {
            if (number == 0)
                return InQueue(plan, ordinal, static_cast<f32>(plan.Holds), look);
            // More people than there is ground within reach: between those in the queue.
            if (number > places)
                return InQueue(plan, ordinal, static_cast<f32>(plan.Holds + number - places), look);
            const glm::vec3& nearby = plan.Nearby[static_cast<i32>(number - 1)];
            Stance out;
            out.At = { nearby.x + 0.3f * (look.x - 0.5f), 0.0f, nearby.y + 0.3f * (look.y - 0.5f) };
            out.Yaw = nearby.z + 0.5f * (look.x - 0.5f);
            return out;
        };
        const f32 moved = past - static_cast<f32>(before);
        Stance out = place(before);
        if (moved <= 0.0f)
            return out;
        const Stance behind = place(before + 1);
        const glm::vec3 way = out.At - behind.At;
        out.Yaw = MixAngle(out.Yaw, behind.Yaw, moved);
        // It looks where it goes.
        if (glm::dot(way, way) > 1e-4f)
            out.Yaw = MixAngle(out.Yaw, std::atan2(way.x, way.z), Ease(4.0f * std::min(moved, 1.0f - moved)));
        out.At = glm::mix(out.At, behind.At, moved);
        out.Floor = glm::mix(out.Floor, behind.Floor, moved);
        return out;
    }

    static Stance InQueue(const Valley& plan, u64 ordinal, f32 ahead, glm::vec2 look)
    {
        // Neighbours in the order stand in different files, and a file keeps its
        // side where four become two.
        constexpr std::array<f32, kFiles> kOrder{ -1.5f, 0.5f, -0.5f, 1.5f };
        const f32 widened = Widened(ahead);
        const f32 file = (kFileWidth * kOrder[ordinal % kFiles] + (ordinal / kFiles % 2 == 0 ? -kRowAside : kRowAside)) * plan.Tightness;
        // At a rope tow they stand one behind the other, 1.6 m apart with skis of 1.9 m: every second one a pair of skis beside.
        // All of them clear of the shed they pass.
        const f32 atHead = plan.Type == Kind::RopeTow ? 0.2f + (ordinal % 2 == 0 ? 0.0f : 0.4f * std::clamp(ahead, 0.0f, 1.0f))
                                                      : (ordinal % 2 == 0 ? -plan.HeadSpread : plan.HeadSpread);
        // Nobody is untidy at the very front: it is where the way in begins.
        const f32 untidy = std::clamp(0.5f * ahead, 0.0f, 1.0f);
        f32 across = glm::mix(atHead, file, widened) + untidy * kUntidyAcross * (look.x - 0.5f);
        f32 distance = QueueDistance(plan, ahead) + untidy * kUntidyAlong * (look.y - 0.5f);
        distance = PastCorners(plan, distance);
        // What lies past the end of the way may be a road. Whoever finds no place on it stands between those at its end, closer
        // to them than people like to.
        const f32 beyond = std::max(distance - plan.Queue.Length(), 0.0f);
        if (beyond > 0.0f && plan.Ends)
        {
            // Not as far forward as the way out of the station, where there is no room beside others.
            const f32 length = plan.Queue.Length(), lane = plan.Queue.Along[(plan.Head > 0 ? plan.Head : plan.Queue.Count - 1) - 1];
            const f32 tail = std::max(length - std::max(lane + kLaneCorner, QueueDistance(plan, kWidenTo)), 1.0f);
            distance = length - std::abs(std::remainder(beyond, 2.0f * tail));
            across = glm::mix(across, kFileWidth * (static_cast<f32>(ordinal % 3) - 1.0f) * plan.Tightness, Ease(beyond / 1.5f));
        }
        Stance middle = plan.Queue.At(distance, plan.Head > 0 && distance > plan.Queue.Along[plan.Head - 1] - kLaneCorner ? kLaneCorner : kCornerRadius);
        // One that goes straight back goes on like that.
        if (beyond > 0.0f && !plan.Ends && plan.Queue.Count > 1)
            middle.At += beyond * glm::normalize(plan.Queue.Points[plan.Queue.Count - 1].At - plan.Queue.Points[plan.Queue.Count - 2].At);
        Stance out = middle;
        out.Yaw = middle.Yaw + std::numbers::pi_v<f32>; // the way runs backwards
        out.At.x += across * std::cos(out.Yaw);
        out.At.z -= across * std::sin(out.Yaw);
        out.Yaw = std::remainder(out.Yaw + untidy * kUntidyYaw * (0.5f * (look.x + look.y) - 0.5f), kTwoPi);
        return out;
    }

    f32 SeatAcross(Kind kind, u32 seats, u32 seat)
    {
        if (kind == Kind::RopeTow)
            return 0.29f;
        return seats > 1 ? (seat == 0 ? -0.28f : 0.28f) : 0.0f;
    }

    // Where a rider stands on the mark, across the carrier's middle, `share` of BoardBar into it.
    static f32 AcrossOnMark(const Valley& plan, u32 seat, f32 share)
    {
        const f32 across = SeatAcross(plan.Type, plan.Seats, seat);
        const f32 room = plan.Seats > 1 ? kArmsRoom * (1.0f - Ease(2.0f * share)) : 0.0f;
        return across + std::copysign(room, across);
    }

    f32 LeadSeconds(const Valley& plan, u32 slot)
    {
        // One more place's length than the way itself: the second of two starts there.
        const f32 walk = (plan.Path.Length() + 1.0f) / kWalkSpeed;
        return plan.BesideBefore + walk - (slot ? kSecondLater : 0.0f);
    }

    f32 ForgottenAfterSeconds()
    {
        return kWaveMost + kShuffleSeconds + kFidgetSeconds;
    }

    Lifts::Rider InLine(const Lifts::Lift& lift, std::span<const Joiner> joining, u32 index)
    {
        const u32 queued = lift.QueueLength();
        if (index < queued)
            return lift.Queue[static_cast<i32>(lift.QueueHead + index)];
        const Joiner& joiner = joining[index - queued];
        return { joiner.Id, joiner.Since, joiner.Level };
    }

    TArray<Departure> Forecast(const Lifts::Lift& lift, const Lifts::Machine& machine, const Valley& plan, bool disruption,
                               u64 now, f64 time, f64 horizon, std::span<const Joiner> joining)
    {
        TArray<Departure> out;
        const u32 waiting = lift.QueueLength() + static_cast<u32>(joining.size());
        if (waiting == 0 || machine.IntervalMs == 0 || machine.CarrierCapacity == 0)
            return out;
        const u32 phase = lift.CarrierPhaseMs % machine.IntervalMs;
        u32 credit = lift.LoadCredit;
        u32 index = 0;
        // Whoever is in front may have missed a seat before now: then it already waits
        // by the mark.
        f64 offered = lift.FrontOfferedMs ? static_cast<f64>(lift.FrontOfferedMs) * 0.001 : -1.0;
        u32 offeredSlot = lift.FrontOfferedSeat;
        for (u64 passMs = now * 1'000 + machine.IntervalMs - phase;; passMs += machine.IntervalMs)
        {
            const f64 pass = static_cast<f64>(passMs) * 0.001;
            // Somebody already offered a seat is followed to the seat it gets.
            if (offered < 0.0 && pass - LeadSeconds(plan, 0) > time + horizon)
                break;
            u32 boarded = 0;
            for (u32 slot = 0; slot < machine.CarrierCapacity && index < waiting; ++slot)
            {
                const Lifts::Rider front = InLine(lift, joining, index);
                if (front.Since * 1'000 >= passMs)
                    break; // it comes as this carrier goes
                if (offered < 0.0)
                {
                    offered = pass;
                    offeredSlot = slot;
                }
                const u32 share = disruption ? machine.LoadingPercent[static_cast<u32>(front.Level)] : 100u;
                credit += share;
                if (credit < 100)
                {
                    // A share of 0 would never board anybody.
                    if (share == 0)
                        return out;
                    continue;
                }
                credit -= 100;
                out.Add({ front.Id, offered, pass, offered - LeadSeconds(plan, offeredSlot), boarded, offeredSlot });
                offered = -1.0;
                ++boarded;
                ++index;
            }
            if (index >= waiting)
                break;
        }
        return out;
    }

    f32 Ahead(std::span<const Departure> departures, u32 index, f64 time)
    {
        f32 ahead = static_cast<f32>(index);
        const u32 count = std::min(index, static_cast<u32>(departures.size()));
        for (u32 k = 0; k < count; ++k)
        {
            const f64 since = time - departures[k].Leave - WaveDelay(index - k);
            if (since <= 0.0)
                continue;
            ahead -= since >= kShuffleSeconds ? 1.0f : Ease(static_cast<f32>(since) / kShuffleSeconds);
        }
        return std::max(ahead, 0.0f);
    }

    // One step a place in the row, now with the left ski and now with the right one: the phase of Shuffle
    // with so many ahead. Where somebody stands it is at 0 or at a half, both of them Queue.
    static f32 StepPhase(f32 ahead)
    {
        const f32 steps = -0.5f * ahead;
        return steps - std::floor(steps);
    }

    // When the last move up of the row was over that is remembered; long ago if none is.
    static f64 StoodSince(std::span<const Departure> departures, u32 index, f64 time)
    {
        f64 since = -std::numeric_limits<f64>::infinity();
        const u32 count = std::min(index, static_cast<u32>(departures.size()));
        for (u32 k = 0; k < count; ++k)
        {
            if (const f64 start = departures[k].Leave + WaveDelay(index - k); start < time)
                since = std::max(since, start + kShuffleSeconds);
        }
        return since;
    }

    f64 StandsUntil(std::span<const Departure> departures, u32 index, f64 from)
    {
        f64 until = index < departures.size() ? departures[index].Leave : std::numeric_limits<f64>::max();
        const u32 count = std::min(index, static_cast<u32>(departures.size()));
        for (u32 k = 0; k < count; ++k)
        {
            const f64 start = departures[k].Leave + WaveDelay(index - k);
            if (start + kShuffleSeconds > from)
                until = std::min(until, std::max(start, from));
        }
        return until;
    }

    namespace
    {
        // The short scenes of the waiting clips, a half of one each, and how often
        // each is played (they add up to 1). Between the two Linger phases a
        // scene can go to and fro for as long as one likes: so one leans on its
        // poles while the next stands on one leg (LINGER in people_motion.py).
        struct Pastime
        {
            Pose Look = Pose::Wait;
            f32 From = 0.0f;
            f32 Often = 0.0f;
            f32 LingerFrom = 0.0f;
            f32 LingerTo = 0.0f;

            // Seconds for once there and back.
            [[nodiscard]] f64 Turn() const
            {
                return 2.0 * static_cast<f64>(LingerTo - LingerFrom) * kClipSeconds;
            }
        };
        constexpr std::array<Pastime, 4> kPastimes{ {
            { Pose::Wait, 0.0f, 0.34f, 0.24f, 0.31f },
            { Pose::Wait, 0.5f, 0.30f, 0.60f, 0.69f },
            { Pose::WaitCold, 0.0f, 0.19f },
            { Pose::WaitCold, 0.5f, 0.17f },
        } };
        // Two neighbours play one half each.
        constexpr Pastime kTells{ Pose::WaitTalk, 0.0f };
        constexpr Pastime kListens{ Pose::WaitTalk, 0.5f };

        // What a person is at, or was last at, when it began, and how often it goes to and fro.
        struct Episode
        {
            f64 Start = 0.0;
            Pastime What;
            u32 Turns = 0;

            [[nodiscard]] f64 End() const
            {
                return Start + kFidgetSeconds + Turns * What.Turn();
            }
        };

        [[nodiscard]] Episode EpisodeAt(u64 person, f64 time)
        {
            const f64 every = kFidgetEvery + kFidgetMore * Unit(person, 23);
            const f64 cycle = std::floor(time / every + Unit(person, 24));
            const u64 turn = person ^ static_cast<u64>(static_cast<i64>(cycle));
            Episode out{ (cycle - Unit(person, 24)) * every, kPastimes.back() };
            // Everybody has a way to stand that they mostly come back to.
            f32 pick = Unit(turn, 26) < kOwnWay ? Unit(person, 27) : Unit(turn, 25);
            for (const Pastime& pastime : kPastimes)
            {
                if (pick < pastime.Often)
                {
                    out.What = pastime;
                    break;
                }
                pick -= pastime.Often;
            }
            // Over before the next one begins.
            if (const f64 once = out.What.Turn(); once > 0.0)
                out.Turns = static_cast<u32>((every - kFidgetPause - kFidgetSeconds) * (0.5 + 0.5 * Unit(turn, 28)) / once);
            return out;
        }

        // How somebody stands from one scene to the next: on one leg or the other, over the
        // poles, a hand on the hip, and never quite still. `free` seconds from anything else.
        void StandOwnWay(u64 person, const Episode& scene, f64 time, f64 free, Moment& out)
        {
            const f64 every = kFidgetEvery + kFidgetMore * Unit(person, 23);
            f32 share = Ease(static_cast<f32>(std::min({ free, time - scene.End(), scene.Start + every - time }) / kIntoWay));
            if (share <= 0.0f)
                return;
            const u64 turn = person ^ static_cast<u64>(std::llround(scene.Start * 16.0));
            constexpr u32 stances = kWays - 1;
            const f32 drawn = Unit(turn, 31);
            const bool gesture = drawn < kGestureShare;
            const u32 stance = std::min(static_cast<u32>(std::max(drawn - kGestureShare, 0.0f) / (1.0f - kGestureShare) * static_cast<f32>(stances)), stances - 1);
            const auto way = static_cast<f32>(gesture ? stances : stance);
            if (gesture)
            {
                share = std::min(share, Ease(static_cast<f32>((scene.End() + kGestureSeconds + kIntoWay - time) / kIntoWay)));
                if (share <= 0.0f)
                    return;
            }
            const f32 stirs = 0.5f - 0.5f * static_cast<f32>(std::cos(std::fmod(time * (0.7 + 0.5 * Unit(person, 32)), 6.283185307179586)));
            out.Way = (way + kWayIn * share + (0.5f - kWayIn) * stirs * Ease(5.0f * share - 4.0f)) / static_cast<f32>(kWays);
        }

        void Play(const Episode& episode, f64 time, Moment& out)
        {
            const Pastime& what = episode.What;
            const f64 wide = 0.5 * what.Turn() / kClipSeconds;
            const f64 at = (time - episode.Start) / kClipSeconds;
            const f64 inside = at - static_cast<f64>(what.LingerFrom - what.From);
            out.Look = what.Look;
            out.Into = time - episode.Start;
            if (episode.Turns == 0 || inside <= 0.0)
                out.Share = what.From + static_cast<f32>(at);
            else if (inside >= (2 * episode.Turns + 1) * wide)
                out.Share = what.From + static_cast<f32>(at - 2 * episode.Turns * wide);
            else
            {
                const f64 turn = std::fmod(inside, 2.0 * wide);
                out.Share = what.LingerFrom + static_cast<f32>(turn <= wide ? turn : 2.0 * wide - turn);
            }
        }

        // Of a row of four the two in the inner files talk: they stand closest side by side.
        // The later one has the other on its left hand (QueuePlace), and tells.
        [[nodiscard]] bool Tells(u64 ordinal)
        {
            return ordinal % kFiles == 2;
        }

        // The talk in this cycle of the pair's own clock, whether or not the row will let
        // them have it. Both work out the same one.
        [[nodiscard]] std::optional<Episode> TalkIn(u64 ordinal, f64 together, i64 cycle)
        {
            if (!LaterOfTwo(ordinal))
                return std::nullopt;
            const Episode talk{ (static_cast<f64>(cycle) + Unit(ordinal / kFiles, 29)) * kTalkEvery, Tells(ordinal) ? kTells : kListens };
            return talk.Start < together + kTalkAfter ? std::nullopt : std::optional(talk);
        }
    } // namespace

    std::optional<u64> LaterOfTwo(u64 ordinal)
    {
        if (Tells(ordinal))
            return ordinal;
        return ordinal % kFiles == 1 ? std::optional(ordinal + 1) : std::nullopt;
    }

    void PassTheTime(u64 person, f64 seconds, Moment& out, f64 from, f64 until)
    {
        if (const Episode episode = EpisodeAt(person, seconds); episode.Start >= from && episode.End() <= until && seconds >= episode.Start && seconds < episode.End())
            Play(episode, seconds, out);
        else
            StandOwnWay(person, episode, seconds, std::max(std::min(seconds - from, until - seconds), 0.0), out);
    }

    Moment Waiting(const Valley& plan, std::span<const Departure> departures, u32 index, u64 ordinal, u64 rider, f64 time, const Row& row)
    {
        Moment out;
        const glm::vec2 look{ Unit(rider, 21), Unit(rider, 22) };
        const Departure* own = index < departures.size() ? &departures[index] : nullptr;
        if (!own || time < own->Leave)
        {
            const f32 ahead = Ahead(departures, index, time);
            out.Place = QueuePlace(plan, ordinal, ahead, look);
            const f32 step = ahead - std::floor(ahead);
            if (step > 1e-4f && step < 1.0f - 1e-4f)
            {
                out.Look = Pose::Shuffle;
                out.Share = StepPhase(ahead); // forward as the places ahead empty
                return out;
            }
            // While the row stands still it talks to its neighbour or does something of its own.
            // This is worked out anew each frame and must come out the same while it lasts, so
            // no scene lingers here: `departures` knows only 5 s ahead, and it forgets a rider
            // who has boarded, with the move of the row that rider caused (ForgottenAfterSeconds).
            if (!row.Foreseen)
                return out;
            Episode scene = EpisodeAt(rider, time);
            scene.Turns = 0;
            bool free = true;
            f64 apart = std::min(time - StoodSince(departures, index, time), StandsUntil(departures, index, time) - time); // from anything else it does
            const auto cycle = static_cast<i64>(std::floor(time / kTalkEvery));
            for (const i64 each : { cycle - 1, cycle, cycle + 1 })
            {
                const auto talk = TalkIn(ordinal, row.Together, each);
                if (!talk)
                    continue;
                if (time < talk->Start || time >= talk->End())
                {
                    // No scene runs into a talk, had or not: that is known too late.
                    free = free && (talk->End() <= scene.Start || talk->Start >= scene.End());
                    apart = std::min(apart, time < talk->Start ? talk->Start - time : time - talk->End());
                    continue;
                }
                if (Tells(ordinal) && index == 0)
                    return out; // the other one has boarded
                const u32 first = Tells(ordinal) ? index - 1 : index;
                // Near the head one of them has the other behind it.
                const bool abreast = Widened(Ahead(departures, first, talk->Start)) >= 0.5f;
                if (abreast && std::min(StandsUntil(departures, first, talk->Start), StandsUntil(departures, first + 1, talk->Start)) >= talk->End())
                    Play(*talk, time, out);
                return out;
            }
            if (time >= scene.End())
                StandOwnWay(rider, scene, time, apart, out);
            else if (free && StandsUntil(departures, index, scene.Start) >= scene.End())
                Play(scene, time, out);
            return out;
        }

        // From its place to the one beside the mark.
        const f32 left = Ahead(departures, index, own->Leave);
        const Stance from = QueuePlace(plan, ordinal, left, look);
        const f32 across = AcrossOnMark(plan, own->Seat, 0.0f);
        // Two abreast all the way, each on the side its file in the queue has, and
        // one a little ahead of the other beside the mark. By its number, not its
        // seat: one who missed a seat is still there when the next in line comes,
        // and neighbours in the order never share a place.
        const f32 side = plan.Seats > 1 ? (ordinal % 2 == 0 ? -1.0f : 1.0f) : 0.0f;
        const f64 arrive = own->First - plan.BesideBefore + (own->Slot ? kSecondLater : 0.0f);
        const f64 stepIn = own->Pass - plan.StepInFrom;
        const auto abreast = [&](Stance at, f32 weight)
        {
            const f32 aside = side * kAbreast * weight;
            at.At.x += aside * std::cos(at.Yaw);
            at.At.z -= aside * std::sin(at.Yaw);
            return at;
        };
        const glm::vec3 ahead(0.0f, 0.0f, -side * kBesideSpread);
        if (time < arrive)
        {
            Way way;
            way.Add({ from.At, from.Floor });
            for (u32 i = 0; i < plan.Path.Count; ++i)
                way.Add(plan.Path.Points[i]);
            const f32 length = way.Length();
            const f32 share = Steadily(static_cast<f32>((time - own->Leave) / (arrive - own->Leave)));
            const f32 gone = share * length;
            out.Place = abreast(way.At(gone), Ease(gone));
            out.Place.At += ahead * Ease((gone - length + kLastSteps) / kLastSteps);
            // Turn out of the row at the start and to the line at the end.
            out.Place.Yaw = MixAngle(from.Yaw, out.Place.Yaw, Ease(gone / 0.6f));
            out.Place.Yaw = MixAngle(out.Place.Yaw, 0.0f, Ease((gone - length + 0.7f) / 0.7f));
            // Onto the ramp from the level, and off it onto the deck.
            out.Place.Slope *= Ease(gone / 0.6f) * Ease((length - gone) / 0.7f);
            // Whole steps, and the first goes on from the shuffle it was in.
            const f32 begun = StepPhase(left);
            const f32 strides = std::max(std::round(2.0f * (begun + length / kStride)), std::floor(2.0f * begun) + 1.0f) * 0.5f;
            const f32 phase = glm::mix(begun, strides, share);
            out.Look = Pose::Shuffle;
            out.Share = phase - std::floor(phase);
            return out;
        }
        const Stance end = abreast(plan.Path.At(plan.Path.Length()), 1.0f);
        const glm::vec3 beside = end.At + ahead;
        const f32 besideFloor = end.Floor;
        const f32 step = static_cast<f32>((time - stepIn) / (plan.StepInFrom - plan.StepInTo));
        const f32 share = Steadily(step);
        out.Place.At = glm::mix(beside, plan.Mark + glm::vec3(across, 0.0f, 0.0f), share);
        // Level with each other only at the end: after a missed seat the two change sides, one before the other.
        // Not before the one who crosses behind the other is nearly across, or their arms meet.
        out.Place.At.z = glm::mix(beside.z, plan.Mark.z, Ease((share - 0.7f) / 0.3f));
        out.Place.Floor = glm::mix(besideFloor, plan.MarkFloor, share);
        if (step > 0.0f && step < 1.0f)
        {
            // Aside, ski by ski; +X is to the left.
            const f32 aside = plan.Mark.x + across - beside.x;
            const f32 steps = share * std::max(std::round(std::abs(aside) / kSideStride), 1.0f);
            out.Look = Pose::SideStep;
            out.Share = steps - std::floor(steps);
            if (aside < 0.0f)
                out.Share = 1.0f - out.Share;
        }
        else if (step >= 1.0f)
        {
            const Moment ready = Taking(plan, own->Seat, time - own->Pass, -1.0e6f);
            out.Look = ready.Look;
            out.Share = ready.Share;
        }
        return out;
    }

    Moment Taking(const Valley& plan, u32 seat, f64 since, f32 carried)
    {
        Moment out;
        const f32 reach = plan.TakeReach();
        // The carrier comes up from behind at the rope's speed. The rider starts
        // one reach before it arrives and has its speed when they meet, one
        // reach past the mark: the gap closes without a step in place or speed.
        const f32 s = std::clamp((carried - (plan.Mark.z - reach)) / (2.0f * reach), 0.0f, 1.0f);
        out.Place.Floor = plan.MarkFloor;
        out.Carried = s;
        out.Look = plan.Type == Kind::Chair ? Pose::BoardChair : Pose::BoardBar;
        // Knees bent for a chair only in the last second before it comes: nobody sits on nothing for longer.
        // Ready kReadyAt early, because over a ridge the rope runs up to a seventh faster along the ground.
        const f64 ready = plan.Type == Kind::Chair ? (plan.Mark.z - reach - plan.CarrierForward) / plan.RopeSpeed - kReadyAt : -kReadyAt;
        const f64 takes = plan.Type == Kind::Chair ? 1.0 - kReadyAt : plan.StepInTo - kReadyAt;
        out.Share = s > 0.0f ? 0.5f + 0.5f * s : 0.5f * std::clamp(static_cast<f32>((since - ready + takes) / takes), 0.0f, 1.0f);
        out.Place.At = plan.Mark + glm::vec3(AcrossOnMark(plan, seat, out.Share), 0.0f, reach * s * s);
        return out;
    }

    Duty AttendantDuty(const Valley& plan, f64 since, f64 until, f64 time, u64 round)
    {
        // The help, in seconds from its carrier passing the wheel: around the moment rider and carrier meet.
        const bool bar = plan.Type == Kind::TBar;
        const f64 slower = static_cast<f64>(kBarClipSpeed) / plan.RopeSpeed;
        const f64 begins = bar ? -kBarPasses * slower : (plan.Mark.z - plan.CarrierForward) / plan.RopeSpeed - kHelpBefore;
        const f64 lasts = bar ? kBarClipSeconds * slower : kHelpSeconds;
        for (const f64 passed : { since, -until })
        {
            const f64 help = (passed - begins) / lasts;
            if (help > 0.0 && help < 1.0)
                return { bar ? Duty::Work::HandsBar : Duty::Work::Helps, static_cast<f32>(help) };
        }
        // Between two of them, `rested` seconds after the last and `left` before the next.
        const f64 rested = since - begins - lasts;
        const f64 left = until + begins;
        const auto scene = [&](f64 begun, f64 whole, u64 which) -> Duty
        {
            if (begun < 0.0 || begun >= whole || whole < kShortDuty)
                return {};
            return { Duty::Work::Waits, (static_cast<f32>(which % kDutyScenes) + static_cast<f32>(begun / whole)) / static_cast<f32>(kDutyScenes) };
        };
        // Scenes from the last help on, and by the clock once nobody has come for a while.
        // The last scene before that lasts until the clock's first one.
        const bool nobody = rested + left >= kNobodySeconds + kDutySeconds;
        const f64 joins = kDutySeconds * std::ceil((time - rested + kNobodySeconds) / kDutySeconds) - (time - rested);
        const bool clock = nobody && rested >= joins;
        if (constexpr f64 last = kNobodySeconds - kDutySeconds; nobody && !clock && rested >= last)
            return scene(rested - last, joins - last, static_cast<u64>(last / kDutySeconds) + round);
        const f64 cell = std::floor((clock ? time : rested) / kDutySeconds);
        f64 begun = (clock ? time : rested) - cell * kDutySeconds;
        auto which = static_cast<u64>(std::max(cell, 0.0)) + (clock ? 0 : round);
        // What is left before the next help goes to the last scene that fits.
        if (begun + left < kDutySeconds && cell > 0.0 && (!clock || rested - begun - kDutySeconds >= joins - 0.001))
        {
            begun += kDutySeconds;
            --which;
        }
        return scene(begun, begun + left < 2.0 * kDutySeconds ? begun + left : kDutySeconds, which);
    }

    BarHold BarInHand(f32 share)
    {
        const f32 seconds = kBarClipSeconds * share;
        const f32 along = kBarClipSpeed * (seconds - kBarPasses);
        return { { kBarFrom - along, glm::mix(kBarHome, kBarHips, BarDrawn(along)), kBarAway },
                 Ease((seconds - kBarTaken + 0.25f) / 0.25f) * (1.0f - Ease((seconds - kBarGiven) / 0.3f)) };
    }

    f32 BarDrawn(f32 along)
    {
        return Ease(along / kBarDownMetres);
    }

    Summit PlanSummit(const Lifts::Machine& machine, f32 halfGauge)
    {
        Summit plan;
        plan.Type = KindOf(machine);
        plan.RopeSpeed = std::max(static_cast<f32>(machine.RopeSpeedMm) * 0.001f, 0.1f);
        plan.HalfGauge = halfGauge;
        const f32 g = halfGauge;
        switch (plan.Type)
        {
            case Kind::TBar:
                // Let go before the notice (#2284), under it, then out between the portals.
                plan.Notice = -1.52f;
                plan.Release = -3.1f;
                plan.Path.Add(Snow(g, plan.Release));
                plan.Path.Add(Snow(g, 0.2f));
                plan.Path.Add(Snow(g + 1.1f, 0.85f));
                plan.Path.Add(Snow(g + 3.2f, 1.1f));
                plan.Straight = 2.9f;
                plan.Footprint = { -3.2f, -3.4f, 3.2f, 4.5f };
                break;
            case Kind::RopeTow:
                // Let go well before the notice, turn out in front of it once the hand is open and glide past it
                // to the machine's side (#2284): between the notice and the wheel it looked too late.
                plan.Notice = -2.53f;
                plan.Release = -5.1f;
                plan.Path.Add(Snow(g + 0.29f, plan.Release));
                plan.Path.Add(Snow(g + 0.29f, -3.7f));
                plan.Path.Add(Snow(g + 2.1f, -3.0f));
                plan.Path.Add(Snow(g + 3.0f, -0.8f));
                plan.Straight = 1.35f;
                plan.Footprint = { -1.8f, -2.8f, 2.4f, 4.1f };
                break;
            case Kind::Chair:
                if (machine.CarrierCapacity > 1)
                {
                    // Let go as soon as the deck is under the skis, and along it before the turn.
                    plan.Release = -3.4f;
                    plan.Straight = 1.0f;
                    plan.Path.Add(Built(g, 1.06f, plan.Release));
                    plan.Path.Add(Built(g, 1.06f, -2.4f));
                    plan.Path.Add(Built(2.32f, 1.06f, -1.95f));
                    plan.Path.Add(Built(2.8f, 1.06f, -1.7f));
                    plan.Path.Add(Built(3.5f, 1.06f, -1.65f));
                    plan.Path.Add(Snow(5.95f, -1.65f));
                    plan.Path.Add(Snow(7.4f, -1.65f));
                    plan.Footprint = { -3.8f, -3.6f, 6.0f, 5.0f };
                }
                else
                {
                    plan.Release = -4.1f;
                    plan.Straight = 1.1f;
                    plan.Path.Add(Built(g, 0.62f, plan.Release));
                    plan.Path.Add(Built(g, 0.62f, -3.0f));
                    plan.Path.Add(Built(1.42f, 0.62f, -2.5f));
                    plan.Path.Add(Built(1.9f, 0.62f, -2.2f));
                    plan.Path.Add(Built(2.7f, 0.62f, -2.1f));
                    plan.Path.Add(Snow(4.7f, -2.1f));
                    plan.Path.Add(Snow(5.9f, -2.1f));
                    plan.Footprint = { -1.3f, -4.4f, 5.0f, 3.8f };
                }
                break;
        }
        plan.Clear = plan.Path.Points[plan.Path.Count - 1].At;
        return plan;
    }

    Moment Leaving(const Summit& plan, u32 seats, u32 seat, f64 since)
    {
        Moment out;
        const f32 stop = plan.ExitSeconds();
        const f32 t = std::clamp(static_cast<f32>(since), 0.0f, stop);
        // At the rope's speed while it goes straight on, so that the carrier behind it does not
        // push, then slower and slower.
        const f32 straight = plan.Straight / plan.RopeSpeed;
        const f32 slowing = std::max(t - straight, 0.0f);
        const f32 gone = plan.RopeSpeed * (t - 0.5f * slowing * slowing / std::max(stop - straight, 0.01f));
        out.Place = plan.Path.At(gone);
        // The way starts on the rope's own line, where the rope tow's rider already stands beside it.
        const f32 seated = plan.Type == Kind::RopeTow ? 0.0f : SeatAcross(plan.Type, seats, seat);
        const f32 further = seats > 1 ? std::copysign(kApartOut - std::abs(seated), seated) : 0.0f;
        // Off at once, as the arms open, and gently into the end: the skis follow, and a sudden end to their
        // turn, added to the way's first bend, whirled the rider round.
        const f32 apartSeconds = plan.Type == Kind::Chair ? kChairApartSeconds : kApartSeconds;
        const f32 gives = std::min(t / apartSeconds, 1.0f);
        const f32 apart = seated + further * gives * gives * (6.0f - 8.0f * gives + 3.0f * gives * gives);
        const f32 heading = out.Place.Yaw;
        // The skis go where the rider goes.
        out.Place.Yaw += std::atan(further * 12.0f * gives * (1.0f - gives) * (1.0f - gives) / apartSeconds / plan.RopeSpeed);
        out.Place.At.x += apart * std::cos(heading);
        out.Place.At.z -= apart * std::sin(heading);
        if (t < kGetOffSeconds)
        {
            out.Look = plan.Type == Kind::Chair ? Pose::GetOffChair : Pose::GetOffBar;
            out.Share = t / kGetOffSeconds;
        }
        else if (t < stop - kSettleUpSeconds)
        {
            out.Look = Pose::Slide;
            out.Share = (t - kGetOffSeconds) / (stop - kSettleUpSeconds - kGetOffSeconds);
        }
        else if (t < stop)
        {
            out.Look = Pose::Settle;
            out.Share = 1.0f - (stop - t) / std::min(kSettleUpSeconds, stop - kGetOffSeconds);
        }
        return out;
    }

    Stance ClearPlace(const Summit& plan, u32 seats, u32 seat)
    {
        return Leaving(plan, seats, seat, plan.ExitSeconds()).Place;
    }

    namespace
    {
        // Something to go round, `Room` metres off and `Wide` metres round its corners.
        struct Obstacle
        {
            Area Ground;
            f32 Room = 0.0f;
            f32 Wide = 0.0f;
            f32 InFront = 0.0f; // metres of detour that are better than its two corners towards +z

            [[nodiscard]] bool Holds(glm::vec2 at) const
            {
                Area wider = Ground;
                wider.Bounds += glm::vec4(-Room, -Room, Room, Room);
                return wider.Contains(at);
            }
        };

        constexpr sizet kMostObstacles = 24; // the station's, the houses by it, the row's and a folded queue's lanes
        constexpr sizet kMostCorners = 7;    // a Way holds these and its ends
        constexpr f32 kNever = std::numeric_limits<f32>::max();
        struct Corners
        {
            std::array<glm::vec2, kMostCorners> At{};
            sizet Count = 0;
        };

        constexpr f32 kBodyRoom = 0.3f; // half a person who stands or walks
        constexpr f32 kSkiRoom = 1.0f;  // and one who passes others with skis on

        // Adds `one`, unless an end of the way is in it: whoever is there goes on from there. An end right beside it
        // only takes the room away.
        void AddObstacle(std::array<Obstacle, kMostObstacles>& all, sizet& count, Obstacle one, glm::vec2 from, glm::vec2 to)
        {
            if (count == all.size() || one.Ground.Contains(from) || one.Ground.Contains(to))
                return;
            while (one.Room > 0.05f && (one.Holds(from) || one.Holds(to)))
                one.Room *= 0.7f;
            if (one.Room <= 0.05f)
                one.Room = 0.0f;
            all[count++] = one;
        }

        // The corners of the shortest way round `obstacles`, in order; empty when the straight line is free. Nothing
        // when there is no way.
        [[nodiscard]] bool ShortestRound(std::span<const Obstacle> obstacles, glm::vec2 from, glm::vec2 to, Corners& corners)
        {
            const auto blocked = [&](glm::vec2 a, glm::vec2 b)
            { return std::ranges::any_of(obstacles, [&](const Obstacle& one)
                                         { return one.Ground.Crosses(a, b, one.Room); }); };
            if (!blocked(from, to))
                return true;
            struct Corner
            {
                glm::vec2 At{ 0.0f };
                f32 Price = 0.0f;
                f32 Best = kNever;
                i32 Before = -1;
                bool Done = false;
            };
            std::array<Corner, 4 * kMostObstacles> known{};
            i32 count = 0;
            for (const Obstacle& one : obstacles.first(std::min(obstacles.size(), kMostObstacles)))
            {
                const glm::vec4& box = one.Ground.Bounds;
                const glm::vec2 right(one.Ground.Forward.y, -one.Ground.Forward.x);
                for (u32 i = 0; i < 4; ++i)
                {
                    const f32 x = i % 2 ? box.z + one.Wide : box.x - one.Wide, z = i / 2 ? box.w + one.Wide : box.y - one.Wide;
                    const glm::vec2 at = one.Ground.Origin + x * right + z * one.Ground.Forward;
                    if (std::ranges::none_of(obstacles, [&](const Obstacle& other)
                                             { return other.Holds(at); }))
                        known[static_cast<sizet>(count++)] = { at, i / 2 ? one.InFront : 0.0f };
                }
            }
            for (i32 i = 0; i < count; ++i)
            {
                if (!blocked(from, known[static_cast<sizet>(i)].At))
                    known[static_cast<sizet>(i)].Best = glm::distance(from, known[static_cast<sizet>(i)].At) + known[static_cast<sizet>(i)].Price;
            }
            f32 best = kNever;
            i32 last = -1;
            for (;;)
            {
                i32 at = -1;
                for (i32 i = 0; i < count; ++i)
                {
                    const Corner& corner = known[static_cast<sizet>(i)];
                    if (!corner.Done && corner.Best < best && (at < 0 || corner.Best < known[static_cast<sizet>(at)].Best))
                        at = i;
                }
                if (at < 0)
                    break;
                Corner& here = known[static_cast<sizet>(at)];
                here.Done = true;
                if (const f32 whole = here.Best + glm::distance(here.At, to); whole < best && !blocked(here.At, to))
                {
                    best = whole;
                    last = at;
                }
                for (i32 i = 0; i < count; ++i)
                {
                    Corner& next = known[static_cast<sizet>(i)];
                    if (const f32 length = here.Best + glm::distance(here.At, next.At) + next.Price; !next.Done && length < next.Best && length < best && !blocked(here.At, next.At))
                    {
                        next.Best = length;
                        next.Before = at;
                    }
                }
            }
            if (last < 0)
                return false;
            sizet turns = 0;
            for (i32 i = last; i >= 0; i = known[static_cast<sizet>(i)].Before)
                ++turns;
            if (turns > kMostCorners)
                return false;
            corners.Count = turns;
            for (i32 i = last; i >= 0; i = known[static_cast<sizet>(i)].Before)
                corners.At[--turns] = known[static_cast<sizet>(i)].At;
            return true;
        }

    } // namespace

    Way WayToQueue(const Valley& plan, glm::vec2 from, glm::vec2 to)
    {
        const bool ramp = plan.Ramp.z > plan.Ramp.x;
        const glm::vec2 place = to;
        const auto box = [](f32 x0, f32 z0, f32 x1, f32 z1)
        { return Area{ glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), { x0, z0, x1, z1 } }; };
        std::array<Obstacle, kMostObstacles> all{};
        sizet count = 0;
        constexpr f32 inFront = 8.0f; // crossing the line below is worse than so much of a detour
        // Nobody brushes the wall, and corners are taken wide. A ramp's bank is low at its edge, and the queue's
        // head stands beside it.
        all[count++] = { box(plan.Footprint.x, plan.Footprint.y, plan.Footprint.z, plan.Footprint.w), 0.3f, 1.0f, inFront };
        if (ramp)
            all[count++] = { box(plan.Ramp.x, plan.Ramp.y, plan.Ramp.z, plan.Ramp.w), 0.1f, 0.5f, inFront };
        const sizet station = count;
        for (const Area& house : std::span(plan.Houses).first(plan.HouseCount))
            AddObstacle(all, count, { house, 0.5f, 1.0f, 0.0f }, from, to);
        const sizet built = count;
        const auto within = [&](glm::vec2 at)
        { return std::ranges::any_of(std::span(all).first(station), [&](const Obstacle& one)
                                     { return one.Holds(at); }); };
        // How far back in the queue that place is follows from the place alone, so that the way stays the same while
        // the queue moves on.
        f32 behind = 0.0f, nearest = kNever;
        glm::vec2 back(0.0f, -1.0f);
        for (u32 i = 0; i + 1 < plan.Queue.Count; ++i)
        {
            const glm::vec2 a(plan.Queue.Points[i].At.x, plan.Queue.Points[i].At.z), b(plan.Queue.Points[i + 1].At.x, plan.Queue.Points[i + 1].At.z);
            const f32 length = glm::distance(a, b);
            if (length < 1e-3f)
                continue; // no direction
            const f32 f = std::clamp(glm::dot(place - a, b - a) / (length * length), 0.0f, 1.0f);
            if (const f32 away = glm::distance(place, glm::mix(a, b, f)); away < nearest)
            {
                nearest = away;
                behind = glm::mix(plan.Queue.Along[i], plan.Queue.Along[i + 1], f);
                back = (b - a) / length;
            }
        }
        // Into it from behind, along its own file: beside it and right before it others stand. It turns with a ski's
        // length of room and slides on into its place.
        constexpr f32 kTurnsIn = 2.7f;
        // Somebody who stands nearby until there is a place has the whole queue to go round.
        const bool loose = nearest > 1.5f * kFileWidth + kRowAside + 1.0f;
        const bool others = behind > 0.4f * kFileSpacing && !loose;
        if (others)
            to += kTurnsIn * back;
        for (f32 further = behind; within(to) && further < behind + 20.0f; further += 0.25f)
        {
            const auto gate = plan.Queue.At(further).At;
            if (!within({ gate.x, gate.z }))
                to = { gate.x, gate.z };
        }
        const auto add = [&](const Area& ground, f32 room, f32 wide)
        { AddObstacle(all, count, { ground, room, wide, 0.0f }, from, to); };
        // The people going up, and those who stand before that place.
        add(box(-plan.HalfGauge - 0.6f, plan.Footprint.w, plan.HalfGauge + 0.9f, plan.Footprint.w + 40.0f), kBodyRoom, 0.8f);
        const f32 until = others ? behind + 0.5f : loose ? plan.Queue.Length()
                                                         : 0.0f;
        const f32 narrow = QueueDistance(plan, kWidenFrom), wide = std::max(QueueDistance(plan, kWidenTo), narrow + 0.1f);
        for (u32 i = 0; i + 1 < plan.Queue.Count && plan.Queue.Along[i] < until; ++i)
        {
            const f32 ends = std::min(plan.Queue.Along[i + 1], until);
            const glm::vec3 a = plan.Queue.Points[i].At;
            const glm::vec3 b = glm::mix(a, plan.Queue.Points[i + 1].At, (ends - plan.Queue.Along[i]) / std::max(plan.Queue.Along[i + 1] - plan.Queue.Along[i], 1e-3f));
            const f32 half = glm::mix(plan.HeadSpread, 1.5f * kFileWidth + kRowAside, Ease((ends - narrow) / (wide - narrow)));
            add(box(std::min(a.x, b.x) - half, std::min(a.z, b.z), std::max(a.x, b.x) + half, std::max(a.z, b.z)), kSkiRoom, kSkiRoom + 0.4f);
        }
        Corners corners;
        const auto round = std::span(all).first(count);
        // Boxed in by the queue there is still the way round what is built.
        if (!ShortestRound(round, from, to, corners))
            (void)ShortestRound(round.first(built), from, to, corners);
        Way way;
        way.Add(Snow(from.x, from.y));
        for (const glm::vec2 corner : std::span(corners.At).first(corners.Count))
            way.Add(Snow(corner.x, corner.y));
        way.Add(Snow(to.x, to.y));
        if (glm::distance(place, to) > 0.0f)
            way.Add(Snow(place.x, place.y));
        return way;
    }

    bool RoundAreas(std::span<const Area> areas, glm::vec2 from, glm::vec2 to, TArray<glm::vec2>& way)
    {
        std::array<Obstacle, kMostObstacles> all{};
        sizet count = 0;
        for (const Area& area : areas)
            AddObstacle(all, count, { area, kBodyRoom, 0.8f }, from, to);
        Corners corners;
        if (!ShortestRound(std::span(all).first(count), from, to, corners))
            return false;
        for (const glm::vec2 corner : std::span(corners.At).first(corners.Count))
            way.Add(corner);
        return true;
    }

    glm::vec2 StopBefore(std::span<const Area> areas, glm::vec2 node, glm::vec2 towards, glm::vec2 look, std::span<const KeepOut> keepOut)
    {
        const f32 first = std::atan2(towards.x, towards.y) + 0.5f * (look.x - 0.5f);
        const auto toward = [](f32 angle)
        { return glm::vec2(std::sin(angle), std::cos(angle)); };
        // From straight ahead to either side, nearer to the way they come first.
        for (u32 turn = 0; turn < 24; ++turn)
        {
            const f32 angle = first + (turn % 2 ? -1.0f : 1.0f) * static_cast<f32>((turn + 1) / 2) * (kTwoPi / 24.0f);
            const glm::vec2 way = toward(angle);
            for (f32 radius = kRingInner + 1.5f * look.y; radius <= kRingOuter; radius += 0.5f)
            {
                const glm::vec2 at = node + radius * way;
                const glm::vec2 comes = node + 24.0f * toward(first);
                const bool inKeepOut = std::ranges::any_of(keepOut, [&](const KeepOut& k)
                                                           { return k.Contains(at, 0.6f); });
                if (!inKeepOut && std::ranges::none_of(areas, [&](const Area& area)
                                                       { return area.Contains(at) || (!area.Contains(comes) && area.Crosses(comes, at)); }))
                    return at;
            }
        }
        return node + kRingOuter * toward(first);
    }

    bool Area::Contains(glm::vec2 world) const
    {
        const glm::vec2 offset = world - Origin;
        const f32 z = glm::dot(offset, Forward);
        const f32 x = glm::dot(offset, glm::vec2(Forward.y, -Forward.x));
        return x > Bounds.x && z > Bounds.y && x < Bounds.z && z < Bounds.w;
    }

    bool Area::Crosses(glm::vec2 from, glm::vec2 to, f32 room) const
    {
        const glm::vec2 right(Forward.y, -Forward.x);
        const glm::vec2 a(glm::dot(from - Origin, right), glm::dot(from - Origin, Forward)), b(glm::dot(to - Origin, right), glm::dot(to - Origin, Forward));
        f32 enter = 0.0f, leave = 1.0f;
        for (i32 axis = 0; axis < 2; ++axis)
        {
            const f32 low = Bounds[axis] - room, high = Bounds[axis + 2] + room;
            const f32 way = b[axis] - a[axis];
            if (std::abs(way) < 1e-6f)
            {
                if (a[axis] <= low || a[axis] >= high)
                    return false;
                continue;
            }
            const f32 one = (low - a[axis]) / way, other = (high - a[axis]) / way;
            enter = std::max(enter, std::min(one, other));
            leave = std::min(leave, std::max(one, other));
        }
        return enter < leave;
    }

    void AddSolids(const Valley& plan, glm::vec2 origin, glm::vec2 forward, TArray<Area>& areas)
    {
        const i32 first = areas.Num();
        AddAreas(plan, origin, forward, areas);
        // The queue is what reaches behind everything else there. The lanes of a folded one lie their own way, all of them close by.
        for (i32 i = first; i < areas.Num(); ++i)
        {
            if (glm::dot(areas[i].Forward, forward) > 0.999f * glm::length(forward))
                areas[i].Bounds.y = std::max(areas[i].Bounds.y, plan.Queue.Points[0].At.z - kQueueSolid);
        }
    }

    void AddAreas(const Valley& plan, glm::vec2 origin, glm::vec2 forward, TArray<Area>& areas)
    {
        constexpr f32 room = 0.8f;
        const f32 g = plan.HalfGauge;
        areas.Add({ origin, forward, { plan.Footprint.x - room, plan.Footprint.y - room, plan.Footprint.z + room, plan.Footprint.w + room } });
        if (plan.Ramp.z > plan.Ramp.x)
            areas.Add({ origin, forward, { plan.Ramp.x - room, plan.Ramp.y - room, plan.Ramp.z + room, plan.Ramp.w + room } });
        // The queue's four files along its way, and the line going up. Its first lane, and all the others together.
        constexpr f32 half = 1.5f * kFileWidth + 1.4f; // the skis of who passes swing out
        const auto lanes = [&](u32 from, u32 to, f32 before)
        {
            glm::vec2 low(plan.Queue.Points[from].At.x, plan.Queue.Points[from].At.z), high = low;
            for (u32 i = from; i <= to; ++i)
            {
                const glm::vec2 at(plan.Queue.Points[i].At.x, plan.Queue.Points[i].At.z);
                low = glm::min(low, at);
                high = glm::max(high, at);
            }
            areas.Add({ origin, forward, { low.x - half, low.y - (plan.Head == 0 ? 0.0f : half), high.x + half, high.y + before } });
        };
        if (plan.Head == 0)
            lanes(0, plan.Queue.Count - 1, room);
        else
        {
            const u32 turn = std::min(plan.Head, plan.Queue.Count - 1);
            lanes(0, turn, room);
            if (turn + 1 < plan.Queue.Count)
            {
                // The others lie the way the second one does, which need not be along the lift.
                const auto flat = [&](u32 i)
                { return glm::vec2(plan.Queue.Points[i].At.x, plan.Queue.Points[i].At.z); };
                const glm::vec2 way = glm::normalize(flat(turn + 1) - flat(turn)), across(way.y, -way.x);
                glm::vec2 low(std::numeric_limits<f32>::max()), high(std::numeric_limits<f32>::lowest());
                for (u32 i = turn; i < plan.Queue.Count; ++i)
                {
                    const glm::vec2 at(glm::dot(flat(i), across), glm::dot(flat(i), way));
                    low = glm::min(low, at);
                    high = glm::max(high, at);
                }
                const glm::vec2 ahead = glm::normalize(forward), right(ahead.y, -ahead.x);
                areas.Add({ origin, way.x * right + way.y * ahead, { low.x - half, low.y - half, high.x + half, high.y + half } });
            }
        }
        areas.Add({ origin, forward, { -g - 1.0f, 0.0f, g + 1.6f, 40.0f } });
    }

    void AddAreas(const Summit& plan, glm::vec2 origin, glm::vec2 forward, TArray<Area>& areas)
    {
        constexpr f32 room = 0.8f;
        const f32 g = plan.HalfGauge;
        areas.Add({ origin, forward, { plan.Footprint.x - room, plan.Footprint.y - room, plan.Footprint.z + room, plan.Footprint.w + room } });
        areas.Add({ origin, forward, { -g - 1.0f, -40.0f, g + 1.0f, 0.0f } });
        // Where the next riders come out: along the last piece of their way, and round its end.
        const glm::vec3& turn = plan.Path.Points[plan.Path.Count - 2].At;
        areas.Add({ origin, forward, { std::min(turn.x, plan.Clear.x - 1.3f), std::min(turn.z, plan.Clear.z - 1.3f), plan.Clear.x + 1.3f, std::max(turn.z, plan.Clear.z + 1.3f) } });
    }

    Place PlaceBeside(u64 guest, glm::vec2 node, std::span<const Area> areas, std::span<const glm::vec2> from, std::span<const KeepOut> keepOut)
    {
        const f32 inner = areas.empty() ? kJunctionInner : kRingInner;
        const f32 outer = areas.empty() ? kJunctionOuter : kRingOuter;
        const auto at = [&](u32 attempt)
        {
            Place out;
            const f32 angle = kTwoPi * Unit(guest, 1 + 32ull * attempt);
            const f32 radius = glm::mix(inner, outer, Unit(guest, 2 + 32ull * attempt));
            out.Offset = { std::sin(angle) * radius, std::cos(angle) * radius };
            out.Yaw = std::remainder(angle + std::numbers::pi_v<f32> + 1.2f * (Unit(guest, 3) - 0.5f), kTwoPi);
            return out;
        };
        std::optional<u32> clear; // the first of its places that at least is free
        for (u32 attempt = 0; attempt < (from.empty() && keepOut.empty() ? kPlaceTries : 6 * kPlaceTries); ++attempt)
        {
            const Place out = at(attempt);
            const glm::vec2 stands = node + out.Offset;
            if (std::ranges::any_of(areas, [&](const Area& area)
                                    { return area.Contains(stands); }))
                continue;
            if (std::ranges::any_of(keepOut, [&](const KeepOut& k)
                                    { return k.Contains(stands, 0.8f); }))
                continue;
            if (std::ranges::none_of(from, [&](glm::vec2 comes)
                                     { return std::ranges::any_of(areas, [&](const Area& area)
                                                                  { return !area.Contains(comes) && area.Crosses(comes, stands); }); }))
                return out;
            if (!clear)
                clear = attempt;
        }
        return at(clear.value_or(kPlaceTries - 1));
    }
} // namespace Kestrel::LiftBoarding
