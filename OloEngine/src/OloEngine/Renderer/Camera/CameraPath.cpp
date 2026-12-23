#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Camera/CameraPath.h"

#include "OloEngine/Math/Math.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace OloEngine::CameraPath
{
    namespace
    {
        // Path samples between two neighbouring points. The distance table is linear between
        // samples, so this bounds how far the speed is from constant.
        constexpr i32 kSamplesPerSpan = 128;

        [[nodiscard]] bool IsUsable(const Point& point)
        {
            return Math::IsFinite(point.At.Position) && std::isfinite(point.At.YawDegrees) && std::isfinite(point.At.PitchDegrees) &&
                   std::isfinite(point.At.RollDegrees) && std::isfinite(point.FovDegrees) && std::isfinite(point.FocusMetres);
        }

        // Cubic Hermite between two values with their slopes per span.
        [[nodiscard]] f32 Hermite(const f32 from, const f32 to, const f32 slopeFrom, const f32 slopeTo, const f32 u)
        {
            const f32 u2 = u * u;
            const f32 u3 = u2 * u;
            return (2.0f * u3 - 3.0f * u2 + 1.0f) * from + (u3 - 2.0f * u2 + u) * slopeFrom + (3.0f * u2 - 2.0f * u3) * to + (u3 - u2) * slopeTo;
        }

        // The slope at a value between its neighbours that never overshoots them (Fritsch-Carlson's
        // harmonic mean): a lens or a tilt that rises between two points stays between them.
        [[nodiscard]] f32 MonotoneSlope(const f32 before, const f32 at, const f32 after)
        {
            const f32 in = at - before;
            const f32 out = after - at;
            return in * out > 0.0f ? 2.0f * in * out / (in + out) : 0.0f;
        }
    } // namespace

    glm::vec3 Forward(const f32 yawDegrees, const f32 pitchDegrees)
    {
        const f32 yaw = glm::radians(yawDegrees);
        const f32 pitch = glm::radians(pitchDegrees);
        return { std::sin(yaw) * std::cos(pitch), -std::sin(pitch), -std::cos(yaw) * std::cos(pitch) };
    }

    glm::quat Orientation(const Pose& pose)
    {
        return glm::angleAxis(glm::radians(-pose.YawDegrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
               glm::angleAxis(glm::radians(-pose.PitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f)) *
               glm::angleAxis(glm::radians(-pose.RollDegrees), glm::vec3(0.0f, 0.0f, 1.0f));
    }

    Pose LookingAt(const glm::vec3& from, const glm::vec3& at)
    {
        const glm::vec3 way = at - from;
        const f32 flat = std::hypot(way.x, way.z);
        const f32 yaw = flat > 0.0f ? glm::degrees(std::atan2(way.x, -way.z)) : 0.0f;
        return { from, yaw, glm::degrees(std::atan2(-way.y, flat)) };
    }

    f32 LerpAngle(const f32 from, const f32 to, const f32 t)
    {
        return from + std::remainder(to - from, 360.0f) * t;
    }

    f32 Flight::Ease(f32 t)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        // The speed rises and falls along a smoothstep over kEase of the time and is constant
        // between. Its integral over the rise is half of it, so the cruise speed is 1 / (1 - kEase).
        constexpr f32 cruise = 1.0f / (1.0f - kEase);
        const auto ramp = [](const f32 x) // the integral of smoothstep from 0 to x, in ramp lengths
        { return x * x * x * (1.0f - 0.5f * x); };
        if (t < kEase)
            return cruise * kEase * ramp(t / kEase);
        if (t > 1.0f - kEase)
            return 1.0f - cruise * kEase * ramp((1.0f - t) / kEase);
        return cruise * (t - 0.5f * kEase);
    }

    Flight::Flight(const std::span<const Point> points, const GroundHeight& ground, const f32 clearance)
    {
        if (points.size() < 2 || !std::ranges::all_of(points, IsUsable))
            return;
        for (const Point& point : points)
        {
            Point next = point;
            if (!m_Points.IsEmpty())
            {
                const f32 before = m_Points.Last().At.YawDegrees;
                next.At.YawDegrees = before + std::remainder(point.At.YawDegrees - before, 360.0f);
            }
            m_Points.Add(next);
        }
        m_Swing.Init(1.0f, m_Points.Num() - 1);
        if (ground)
            StayOver(ground);

        f32 distance = 0.0f;
        m_Samples.Add({ 0.0f, 0.0f, 0.0f });
        for (i32 span = 0; span + 1 < m_Points.Num(); ++span)
        {
            const bool turn = glm::distance(m_Points[span].At.Position, m_Points[span + 1].At.Position) < 1.0e-3f;
            glm::vec3 last = PositionAt(static_cast<f32>(span));
            for (i32 i = 1; i <= kSamplesPerSpan; ++i)
            {
                const f32 parameter = static_cast<f32>(span) + static_cast<f32>(i) / static_cast<f32>(kSamplesPerSpan);
                const glm::vec3 at = PositionAt(parameter);
                distance += turn ? kTurnMetres / static_cast<f32>(kSamplesPerSpan) : glm::distance(last, at);
                last = at;
                m_Samples.Add({ distance, parameter, 0.0f });
            }
        }
        if (ground)
            LiftAbove(ground, clearance);
    }

    f32 Flight::Length() const
    {
        return m_Samples.IsEmpty() ? 0.0f : m_Samples.Last().Distance;
    }

    glm::vec3 Flight::PositionAt(const f32 parameter) const
    {
        const i32 last = m_Points.Num() - 1;
        const i32 span = std::clamp(static_cast<i32>(parameter), 0, last - 1);
        const f32 u = std::clamp(parameter - static_cast<f32>(span), 0.0f, 1.0f);
        const glm::vec3 b = m_Points[span].At.Position;
        const glm::vec3 c = m_Points[span + 1].At.Position;
        // Beyond the ends the path goes straight on.
        const glm::vec3 a = span > 0 ? m_Points[span - 1].At.Position : 2.0f * b - c;
        const glm::vec3 d = span + 2 <= last ? m_Points[span + 2].At.Position : 2.0f * c - b;

        // Centripetal knots: the square root of each chord.
        const auto knot = [](const glm::vec3& from, const glm::vec3& to)
        { return std::sqrt(std::max(glm::distance(from, to), 1.0e-6f)); };
        const f32 ab = knot(a, b);
        const f32 bc = knot(b, c);
        const f32 cd = knot(c, d);
        if (glm::distance(b, c) < 1.0e-3f)
            return b;
        const glm::vec3 slopeB = bc * ((b - a) / ab - (c - a) / (ab + bc) + (c - b) / bc);
        const glm::vec3 slopeC = bc * ((c - b) / bc - (d - b) / (bc + cd) + (d - c) / cd);
        glm::vec3 out;
        for (glm::length_t i = 0; i < 3; ++i)
            out[i] = Hermite(b[i], c[i], m_Swing[span] * slopeB[i], m_Swing[span] * slopeC[i], u);
        return out;
    }

    void Flight::StayOver(const GroundHeight& ground)
    {
        const auto isThere = [&ground](const glm::vec3& at)
        {
            const auto height = ground(at.x, at.z);
            return height && std::isfinite(*height);
        };
        for (i32 span = 0; span + 1 < m_Points.Num(); ++span)
        {
            // A flight someone planned from beyond the ground may go there.
            if (!isThere(m_Points[span].At.Position) || !isThere(m_Points[span + 1].At.Position))
                continue;
            const auto staysOver = [&]
            {
                for (i32 i = 1; i < kSamplesPerSpan; ++i)
                {
                    if (!isThere(PositionAt(static_cast<f32>(span) + static_cast<f32>(i) / static_cast<f32>(kSamplesPerSpan))))
                        return false;
                }
                return true;
            };
            // Shorter slopes keep the direction at both points, so a curve drawn in a little
            // still has no corner.
            for (const f32 swing : { 1.0f, 0.75f, 0.5f, 0.25f, 0.125f, 0.0f })
            {
                m_Swing[span] = swing;
                if (staysOver())
                    break;
            }
        }
    }

    f32 Flight::Smooth(const f32 parameter, f32 (*value)(const Point&)) const
    {
        const i32 last = m_Points.Num() - 1;
        const i32 span = std::clamp(static_cast<i32>(parameter), 0, last - 1);
        const f32 u = std::clamp(parameter - static_cast<f32>(span), 0.0f, 1.0f);
        const f32 b = value(m_Points[span]);
        const f32 c = value(m_Points[span + 1]);
        const f32 slopeB = span > 0 ? MonotoneSlope(value(m_Points[span - 1]), b, c) : c - b;
        const f32 slopeC = span + 2 <= last ? MonotoneSlope(b, c, value(m_Points[span + 2])) : c - b;
        return Hermite(b, c, slopeB, slopeC, u);
    }

    void Flight::LiftAbove(const GroundHeight& ground, const f32 clearance)
    {
        const i32 count = m_Samples.Num();
        TArray<f32> needed;
        needed.SetNumZeroed(count);
        f32 most = 0.0f;
        f32 longest = 0.0f;
        for (i32 i = 0; i < count; ++i)
        {
            // Halfway to the next sample too: what is needed there both ends must give.
            const i32 next = std::min(i + 1, count - 1);
            for (const f32 between : { 0.0f, 0.5f })
            {
                const glm::vec3 at = PositionAt(glm::mix(m_Samples[i].Parameter, m_Samples[next].Parameter, between));
                const auto height = ground(at.x, at.z);
                if (!height || !std::isfinite(*height))
                    continue;
                const f32 lift = std::max(0.0f, *height + clearance - at.y);
                needed[i] = std::max(needed[i], lift);
                if (between > 0.0f)
                    needed[next] = std::max(needed[next], lift);
                most = std::max(most, lift);
            }
            longest = std::max(longest, m_Samples[next].Distance - m_Samples[i].Distance);
        }
        if (!(most > 0.0f))
            return;
        // Widened by a reach and then averaged over the same reach: an average of values that are
        // each at least the need at a sample is at least that need, so the path is above the ground
        // everywhere. The reach makes the climb one in four at the highest obstacle, begun well
        // before it.
        const f32 reach = std::max(2.0f * most, 2.0f * longest);
        const auto over = [&](const TArray<f32>& values, auto&& take)
        {
            i32 from = 0;
            i32 to = 0;
            for (i32 i = 0; i < count; ++i)
            {
                while (m_Samples[i].Distance - m_Samples[from].Distance > reach)
                    ++from;
                while (to + 1 < count && m_Samples[to + 1].Distance - m_Samples[i].Distance <= reach)
                    ++to;
                take(i, std::span<const f32>(values.GetData() + from, static_cast<sizet>(to - from + 1)));
            }
        };
        TArray<f32> widened;
        widened.SetNumZeroed(count);
        over(needed, [&](const i32 i, const std::span<const f32> around)
             { widened[i] = std::ranges::max(around); });
        over(widened, [&](const i32 i, const std::span<const f32> around)
             {
            const f32 mean = std::accumulate(around.begin(), around.end(), 0.0f) / static_cast<f32>(around.size());
            // The first and the last point stay where they were put, unless they are too low
            // themselves: what is lifted for a ridge nearby fades out towards them.
            const f32 end = std::min(m_Samples[i].Distance, Length() - m_Samples[i].Distance);
            const f32 inside = std::clamp(end / std::min(reach, 0.25f * Length()), 0.0f, 1.0f);
            m_Samples[i].Lift = std::max(needed[i], mean * inside * inside * (3.0f - 2.0f * inside)); });
    }

    Point Flight::At(const f32 t) const
    {
        OLO_CORE_ASSERT(!IsEmpty(), "CameraPath::Flight::At on an empty flight");
        if (IsEmpty())
            return {};
        const f32 distance = Ease(t) * Length();
        i32 low = 0;
        i32 high = m_Samples.Num() - 1;
        while (high - low > 1)
        {
            const i32 middle = (low + high) / 2;
            (m_Samples[middle].Distance <= distance ? low : high) = middle;
        }
        const Sample& from = m_Samples[low];
        const Sample& to = m_Samples[high];
        const f32 step = to.Distance - from.Distance;
        const f32 u = step > 0.0f ? std::clamp((distance - from.Distance) / step, 0.0f, 1.0f) : 0.0f;
        const f32 parameter = glm::mix(from.Parameter, to.Parameter, u);

        Point out;
        out.At.Position = PositionAt(parameter);
        out.At.Position.y += glm::mix(from.Lift, to.Lift, u);
        out.At.YawDegrees = Smooth(parameter, [](const Point& p)
                                   { return p.At.YawDegrees; });
        out.At.PitchDegrees = Smooth(parameter, [](const Point& p)
                                     { return p.At.PitchDegrees; });
        out.At.RollDegrees = Smooth(parameter, [](const Point& p)
                                    { return p.At.RollDegrees; });
        out.FovDegrees = Smooth(parameter, [](const Point& p)
                                { return p.FovDegrees; });
        out.FocusMetres = Smooth(parameter, [](const Point& p)
                                 { return p.FocusMetres; });
        return out;
    }

    Pose OnCircle(const glm::vec3& centre, const f32 radius, const f32 height, const f32 bearingDegrees)
    {
        const f32 bearing = glm::radians(bearingDegrees);
        return LookingAt(centre + glm::vec3(std::sin(bearing) * radius, height, -std::cos(bearing) * radius), centre);
    }

    f32 BearingFrom(const glm::vec3& centre, const glm::vec3& from)
    {
        const glm::vec3 way = from - centre;
        return std::hypot(way.x, way.z) > 0.0f ? glm::degrees(std::atan2(way.x, -way.z)) : 0.0f;
    }
} // namespace OloEngine::CameraPath
