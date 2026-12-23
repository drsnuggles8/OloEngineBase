#include "OloEnginePCH.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"

#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Physics3D/SceneQueries.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <glm/gtc/constants.hpp>
#include <limits>

namespace OloEngine
{
    namespace
    {
        // How long each movement takes to settle: seconds until about a third of the way is left.
        constexpr f64 kTurnSettle = 0.03;
        constexpr f64 kZoomSettle = 0.08;
        constexpr f64 kPanSettle = 0.06;
        constexpr f64 kLiftSettle = 0.35;
        constexpr f64 kDistanceSettle = 0.3;
        // View distances a second over the ground at full speed.
        constexpr f64 kPanSpeed = 0.9;
        constexpr f64 kFastestGlide = 2.0;
        // How much of the zoom a tilt takes to come back to its natural value, as a natural log.
        constexpr f64 kTiltReturn = 0.7;
        // The natural tilt runs from the slope close up to the map far away.
        constexpr f64 kNearPitch = glm::radians(26.0);
        constexpr f64 kFarPitch = glm::radians(78.0);
        // It is map-like from this share of the zoom range on, not only at its very end.
        constexpr f64 kMapShare = 0.92;
        // The flattest ray that can hold on to the ground.
        constexpr f64 kFlattestGrab = glm::radians(5.0);
        // Zooming in stops where the ground would raise the camera further than this.
        constexpr f64 kMostRaise = glm::radians(12.0);
        // How steeply the camera rises over an obstacle it comes near. Tilting up also carries it
        // forward, towards the obstacle: a steeper slope would lift it in one jump at the end.
        constexpr f64 kObstacleSlope = 0.75;
        constexpr f64 kSettled = 1e-6;

        constexpr f64 kMinPitch = glm::radians(static_cast<f64>(StrategyCameraRig::kMinPitchDegrees));
        constexpr f64 kMaxPitch = glm::radians(static_cast<f64>(StrategyCameraRig::kMaxPitchDegrees));

        // A value following a target that moves evenly from `from` to `to` during the frame, with
        // the settling time `settle`: the exact solution, so two half frames equal one whole one.
        [[nodiscard]] f64 Follow(const f64 value, const f64 from, const f64 to, const f64 dt, const f64 settle)
        {
            const f64 rate = (to - from) / dt;
            return to - rate * settle + (value - from + rate * settle) * std::exp(-dt / settle);
        }

        struct Axes
        {
            glm::dvec3 Right;
            glm::dvec3 Up;
            glm::dvec3 Forward;
        };

        [[nodiscard]] Axes AxesOf(const f64 yaw, const f64 pitch)
        {
            const glm::dvec3 forward{ -std::sin(yaw) * std::cos(pitch), -std::sin(pitch), -std::cos(yaw) * std::cos(pitch) };
            const glm::dvec3 right{ std::cos(yaw), 0.0, -std::sin(yaw) };
            return { right, glm::cross(right, forward), forward };
        }

        // `point` as seen from `eye`, in the camera's own frame.
        [[nodiscard]] glm::dvec3 ToCamera(const Axes& axes, const glm::dvec3& eye, const glm::dvec3& point)
        {
            const glm::dvec3 offset = point - eye;
            return { glm::dot(offset, axes.Right), glm::dot(offset, axes.Up), glm::dot(offset, axes.Forward) };
        }

        // The eye that sees `point` at `seen` in its own frame.
        [[nodiscard]] glm::dvec3 EyeFor(const Axes& axes, const glm::dvec3& point, const glm::dvec3& seen)
        {
            return point - (axes.Right * seen.x + axes.Up * seen.y + axes.Forward * seen.z);
        }

        // Turned down until it meets the ground at a usable angle.
        [[nodiscard]] glm::dvec3 Grounded(const glm::dvec3& direction)
        {
            const f64 limit = -std::sin(kFlattestGrab);
            const f64 level = std::hypot(direction.x, direction.z);
            if (direction.y <= limit || level < kSettled)
                return direction;
            const f64 scale = std::cos(kFlattestGrab) / level;
            return { direction.x * scale, limit, direction.z * scale };
        }

        // Where a ray enters an upright box; nullopt when it misses or starts inside.
        [[nodiscard]] std::optional<f64> EnterBox(const glm::dvec3& origin, const glm::dvec3& direction, const StrategyCameraObstacle& box)
        {
            f64 enter = 0.0;
            f64 leave = std::numeric_limits<f64>::max();
            for (glm::length_t axis = 0; axis < 3; ++axis)
            {
                const f64 low = static_cast<f64>(box.Center[axis] - box.HalfSize[axis]) - origin[axis];
                const f64 high = static_cast<f64>(box.Center[axis] + box.HalfSize[axis]) - origin[axis];
                if (std::abs(direction[axis]) < 1e-12)
                {
                    if (low > 0.0 || high < 0.0)
                        return std::nullopt;
                    continue;
                }
                const f64 a = low / direction[axis];
                const f64 b = high / direction[axis];
                enter = std::max(enter, std::min(a, b));
                leave = std::min(leave, std::max(a, b));
            }
            return enter > 0.0 && enter <= leave ? std::optional<f64>(enter) : std::nullopt;
        }
    } // namespace

    std::optional<f32> QueryStrategyGround(JoltScene& physics, glm::vec2 xz, f32 radius, f32 bottom, f32 top)
    {
        // Start with the entire near-plane sphere above the search ceiling.
        // A sphere already intersecting the ground reports zero travel.
        const f32 startY = top + std::max(radius, 0.0f);
        const f32 travel = startY - bottom;
        const glm::vec3 origin{ xz.x, startY, xz.y };
        constexpr glm::vec3 down{ 0.0f, -1.0f, 0.0f };
        SceneQueryHit hit;
        const bool found = radius > 0.0f
                               ? physics.CastShape(SphereCastInfo(origin, down, radius, travel), hit)
                               : physics.CastRay(RayCastInfo(origin, down, travel), hit);
        if (found)
            return startY - hit.m_Distance;
        return std::nullopt;
    }

    std::optional<f32> QueryStrategyRay(JoltScene& physics, const glm::vec3 origin, const glm::vec3 direction)
    {
        constexpr f32 farthest = 40'000.0f;
        SceneQueryHit hit;
        if (physics.CastRay(RayCastInfo(origin, direction, farthest), hit))
            return hit.m_Distance;
        return std::nullopt;
    }

    glm::dvec2 StrategyCameraRig::Project(const StrategyCameraPose& pose, const StrategyCameraLens& lens, const glm::dvec3& point)
    {
        const auto axes = AxesOf(static_cast<f64>(pose.Rotation.y), -static_cast<f64>(pose.Rotation.x));
        const glm::dvec3 seen = ToCamera(axes, glm::dvec3(pose.Position), point);
        const f64 tangent = lens.TanHalfFov;
        return { (seen.x / (seen.z * tangent * lens.Aspect) + 1.0) * 0.5, (1.0 - seen.y / (seen.z * tangent)) * 0.5 };
    }

    void StrategyCameraRig::LookFrom(const StrategyCameraSettings& settings, const glm::vec3& focus, const f32 yaw, const f32 pitch,
                                     const f32 distance)
    {
        *this = StrategyCameraRig{};
        m_Settings = settings;
        m_Yaw = m_TargetYaw = yaw;
        m_Pitch = m_TargetPitch = std::clamp<f64>(pitch, kMinPitch, kMaxPitch);
        m_Distance = std::clamp<f64>(distance, settings.MinDistance, settings.MaxDistance);
        m_Eye = glm::dvec3(focus) - AxesOf(m_Yaw, m_Pitch).Forward * m_Distance;
        m_ShownEye = m_Eye;
        m_ShownPitch = m_Pitch;
        m_Pose = { glm::vec3(m_ShownEye), { static_cast<f32>(-m_ShownPitch), static_cast<f32>(m_Yaw), 0.0f } };
    }

    void StrategyCameraRig::FollowOrigin(const glm::vec3& sceneOrigin)
    {
        if (m_SceneOriginSampled)
        {
            const glm::vec3 shift = m_SceneOrigin - sceneOrigin;
            const glm::vec2 xz{ shift.x, shift.z };
            m_Settings.MinFocus += xz;
            m_Settings.MaxFocus += xz;
            m_Settings.GroundBottom += shift.y;
            m_Settings.GroundTop += shift.y;
            m_Eye += glm::dvec3(shift);
            m_ShownEye += glm::dvec3(shift);
            m_Pose.Position += shift;
            if (m_Anchor)
                *m_Anchor += glm::dvec3(shift);
        }
        m_SceneOrigin = sceneOrigin;
        m_SceneOriginSampled = true;
    }

    f64 StrategyCameraRig::NaturalPitch(const f64 logDistance) const
    {
        const f64 nearest = std::log(static_cast<f64>(m_Settings.MinDistance));
        const f64 range = (std::log(static_cast<f64>(m_Settings.MaxDistance)) - nearest) * kMapShare;
        const f64 share = range > kSettled ? std::clamp((logDistance - nearest) / range, 0.0, 1.0) : 1.0;
        return kNearPitch + (kFarPitch - kNearPitch) * share * share * (3.0 - 2.0 * share);
    }

    f64 StrategyCameraRig::PitchAt(const f64 logDistance) const
    {
        const f64 natural = NaturalPitch(logDistance);
        return natural + m_Tilt * (m_Tilt > 0.0 ? kMaxPitch - natural : natural - kMinPitch);
    }

    f64 StrategyCameraRig::TiltFor(const f64 pitch, const f64 logDistance) const
    {
        const f64 natural = NaturalPitch(logDistance);
        const f64 tilt = pitch >= natural ? (pitch - natural) / (kMaxPitch - natural) : (pitch - natural) / (natural - kMinPitch);
        return std::clamp(tilt, -1.0, 1.0);
    }

    glm::dvec3 StrategyCameraRig::Focus() const
    {
        return m_Eye + AxesOf(m_Yaw, m_Pitch).Forward * m_Distance;
    }

    glm::dvec3 StrategyCameraRig::PointerRay(const glm::vec2 pointer, const StrategyCameraLens& lens) const
    {
        const auto axes = AxesOf(m_Yaw, m_Pitch);
        const f64 tangent = lens.TanHalfFov;
        return glm::normalize(axes.Right * ((2.0 * pointer.x - 1.0) * tangent * lens.Aspect) +
                              axes.Up * ((1.0 - 2.0 * pointer.y) * tangent) + axes.Forward);
    }

    std::optional<f64> StrategyCameraRig::CastRay(const StrategyCameraWorld& world, const glm::dvec3& origin, const glm::dvec3& direction)
    {
        std::optional<f64> nearest;
        if (const auto hit = world.Ray(glm::vec3(origin), glm::vec3(direction)))
            nearest = *hit;
        for (const auto& box : world.Obstacles)
        {
            if (const auto hit = EnterBox(origin, direction, box); hit && (!nearest || *hit < *nearest))
                nearest = hit;
        }
        return nearest;
    }

    glm::dvec3 StrategyCameraRig::PickAnchor(const glm::vec2 pointer, const StrategyCameraLens& lens, const StrategyCameraWorld& world) const
    {
        glm::dvec3 direction = PointerRay(pointer, lens);
        auto distance = CastRay(world, m_Eye, direction);
        if (!distance)
        {
            // Sky under the pointer: the middle of the view.
            direction = AxesOf(m_Yaw, m_Pitch).Forward;
            distance = CastRay(world, m_Eye, direction);
        }
        return m_Eye + direction * std::min(distance.value_or(m_Distance), kFarthestAnchor * m_Distance);
    }

    void StrategyCameraRig::BeginGrab(const glm::vec2 pointer, const StrategyCameraLens& lens, const StrategyCameraWorld& world)
    {
        const glm::dvec3 direction = Grounded(PointerRay(pointer, lens));
        const f64 farthest = kFarthestGrab * m_Distance;
        m_GrabDistance = std::min(CastRay(world, m_Eye, direction).value_or(farthest), farthest);
        m_Anchor = m_Eye + direction * m_GrabDistance;
        m_GrabVelocity = {};
        m_Velocity = {};
    }

    void StrategyCameraRig::Commit()
    {
        if (!m_Raised)
            return;
        m_Eye = m_ShownEye;
        m_Pitch = m_TargetPitch = m_ShownPitch;
        m_Raised = false;
    }

    void StrategyCameraRig::ChooseAnchor(const StrategyCameraIntent& intent, const StrategyCameraLens& lens, const StrategyCameraWorld& world)
    {
        if (intent.Gesture != m_Held)
        {
            Commit();
            if (m_Held == StrategyCameraGesture::Grab)
            {
                // The ground glides on as it was let go, but a flick near the horizon is no throw.
                const f64 speed = glm::length(m_GrabVelocity);
                m_Velocity = speed > kFastestGlide ? m_GrabVelocity * (kFastestGlide / speed) : m_GrabVelocity;
            }
            m_Held = intent.Gesture;
            if (m_Held != StrategyCameraGesture::None)
            {
                m_PendingLift = 0.0;
                m_AnchorOwner = AnchorOwner::Held;
                if (m_Held == StrategyCameraGesture::Turn)
                    m_Anchor = PickAnchor(intent.Pointer, lens, world);
                else
                    BeginGrab(intent.Pointer, lens, world);
            }
            else
            {
                // What still settles does so round the same place.
                m_AnchorOwner = AnchorOwner::Wheel;
            }
        }
        if (m_Held != StrategyCameraGesture::None)
            return;
        if (std::abs(intent.WheelZoom) > 0.0f)
        {
            Commit();
            m_PendingLift = 0.0;
            m_Anchor = PickAnchor(intent.Pointer, lens, world);
            m_AnchorOwner = AnchorOwner::Wheel;
        }
        else if ((std::abs(intent.TurnRate) > 0.0f || std::abs(intent.ZoomRate) > 0.0f) && m_AnchorOwner != AnchorOwner::Keys)
        {
            Commit();
            m_Anchor = Focus();
            m_AnchorOwner = AnchorOwner::Keys;
        }
    }

    f64 StrategyCameraRig::MoveRoundAnchor(const f64 dt, const StrategyCameraIntent& intent)
    {
        // Heading. To the right is towards smaller yaw.
        const f64 yawBefore = m_TargetYaw;
        m_TargetYaw -= static_cast<f64>(intent.Turn.x) + static_cast<f64>(intent.TurnRate) * dt;
        const f64 yaw = Follow(m_Yaw, yawBefore, m_TargetYaw, dt, kTurnSettle);

        // Distance.
        const f64 nearest = std::log(static_cast<f64>(m_Settings.MinDistance));
        const f64 farthest = std::log(static_cast<f64>(m_Settings.MaxDistance));
        const f64 before = std::log(m_Distance);
        const f64 zoomFrom = std::clamp(before + m_PendingZoom + static_cast<f64>(intent.WheelZoom), nearest, farthest);
        const f64 zoomTo = std::clamp(zoomFrom + static_cast<f64>(intent.ZoomRate) * dt, nearest, farthest);
        f64 zoom = Follow(before, zoomFrom, zoomTo, dt, kZoomSettle) - before;
        m_PendingZoom = zoomTo - before - zoom;
        if (m_Anchor)
        {
            // Never nearer to the anchor itself than the nearest view distance.
            const f64 room = std::min(0.0, nearest - std::log(std::max(glm::distance(*m_Anchor, m_Eye), 1e-3)));
            if (zoom < room)
            {
                zoom = room;
                m_PendingZoom = 0.0;
            }
        }
        if (std::abs(m_PendingZoom) < 1e-5)
            m_PendingZoom = 0.0;

        // Tilt: the player's own first, then what the new distance asks for.
        const f64 pitchBefore = m_TargetPitch;
        if (std::abs(intent.Turn.y) > 0.0f)
        {
            m_TargetPitch = std::clamp(m_TargetPitch + static_cast<f64>(intent.Turn.y), kMinPitch, kMaxPitch);
            m_Tilt = TiltFor(m_TargetPitch, before);
        }
        if (std::abs(zoom) > 1e-12)
        {
            const f64 off = m_TargetPitch - PitchAt(before);
            m_TargetPitch = std::clamp(PitchAt(before + zoom) + off * std::exp(-std::abs(zoom) / kTiltReturn), kMinPitch, kMaxPitch);
        }
        const f64 pitch = Follow(m_Pitch, pitchBefore, m_TargetPitch, dt, kTurnSettle);

        // The anchor keeps its place in the camera's own frame; only its distance scales.
        if (m_Anchor)
        {
            m_Eye = EyeFor(AxesOf(yaw, pitch), *m_Anchor, ToCamera(AxesOf(m_Yaw, m_Pitch), m_Eye, *m_Anchor) * std::exp(zoom));
            if (m_Held == StrategyCameraGesture::Grab)
            {
                // Keep a grabbed camera on or above the Grounded() cone around its anchor so
                // lowering the pitch while zooming in cannot drop the eye to or below the anchor.
                const glm::dvec3 offset = *m_Anchor - m_Eye;
                if (const f64 length = glm::length(offset); length > kSettled)
                    m_Eye = *m_Anchor - Grounded(offset / length) * length;
            }
        }
        m_Yaw = yaw;
        m_Pitch = pitch;
        m_Distance *= std::exp(zoom);
        return zoom;
    }

    f64 StrategyCameraRig::GroundUnderView(const glm::dvec3& eye, const f64 reach, const StrategyCameraWorld& world) const
    {
        // Right and forward, in shares of the reach: from under the camera to beyond what it looks
        // at. The mean over them follows the mountain and not its bumps.
        constexpr std::array<glm::dvec2, 7> places{ { { 0.0, 0.0 }, { 0.0, 0.33 }, { 0.0, 0.67 }, { 0.0, 1.0 }, { 0.0, 1.33 }, { -0.35, 0.8 }, { 0.35, 0.8 } } };
        const glm::dvec2 right{ std::cos(m_Yaw), -std::sin(m_Yaw) };
        const glm::dvec2 forward{ -std::sin(m_Yaw), -std::cos(m_Yaw) };
        const f64 level = eye.y - m_Distance * std::sin(m_Pitch);
        f64 sum = 0.0;
        for (const auto& place : places)
        {
            const glm::dvec2 xz = glm::dvec2(eye.x, eye.z) + (right * place.x + forward * place.y) * reach;
            const auto ground = world.Ground(glm::vec2(xz), 0.0f);
            // Off the map the view's own level counts, so an edge does not pull the camera down.
            sum += ground ? static_cast<f64>(*ground) : level;
        }
        return sum / static_cast<f64>(places.size());
    }

    void StrategyCameraRig::MoveOverGround(const f64 dt, const StrategyCameraIntent& intent, const StrategyCameraLens& lens,
                                           const StrategyCameraWorld& world, const glm::dvec3& allowed)
    {
        const glm::dvec3 focus = Focus();
        const glm::dvec2 right{ std::cos(m_Yaw), -std::sin(m_Yaw) };
        const glm::dvec2 forward{ -std::sin(m_Yaw), -std::cos(m_Yaw) };
        const bool grabbing = m_Held == StrategyCameraGesture::Grab && m_Anchor;
        glm::dvec2 move{};
        if (grabbing)
        {
            // At the same height, to where the pointer's ray meets the ground that was grabbed.
            if (m_Eye.y > m_Anchor->y)
            {
                const glm::dvec3 ray = Grounded(PointerRay(intent.Pointer, lens));
                const f64 reach = std::clamp((m_Anchor->y - m_Eye.y) / ray.y, 0.0, std::max(kFarthestGrab * m_Distance, m_GrabDistance));
                const glm::dvec3 eye = *m_Anchor - ray * reach;
                move = { eye.x - m_Eye.x, eye.z - m_Eye.z };
            }
            const glm::dvec2 now = glm::dvec2(glm::dot(move, right), glm::dot(move, forward)) / (m_Distance * dt);
            m_GrabVelocity += (now - m_GrabVelocity) * -std::expm1(-dt / 0.05);
        }
        else
        {
            const glm::dvec2 wanted = glm::dvec2(intent.PanRate) / std::max(1.0, glm::length(glm::dvec2(intent.PanRate))) * kPanSpeed;
            const glm::dvec2 travel = wanted * dt + (m_Velocity - wanted) * (kPanSettle * -std::expm1(-dt / kPanSettle));
            m_Velocity = wanted + (m_Velocity - wanted) * std::exp(-dt / kPanSettle);
            if (glm::length(m_Velocity) < 1e-4 && glm::length(wanted) < kSettled)
                m_Velocity = {};
            move = (right * travel.x + forward * travel.y) * m_Distance;
        }

        // The view stays on the map. Where it was outside already (a turn near the edge, or the
        // distance eased) it may not go further out, and is never pulled back by itself.
        const auto keep = [](const f64 from, const f64 to, const f32 low, const f32 high)
        { return std::clamp(to, std::min<f64>(low, from), std::max<f64>(high, from)); };
        move.x = keep(allowed.x, focus.x + move.x, m_Settings.MinFocus.x, m_Settings.MaxFocus.x) - focus.x;
        move.y = keep(allowed.z, focus.z + move.y, m_Settings.MinFocus.y, m_Settings.MaxFocus.y) - focus.z;

        const glm::dvec3 before = m_Eye;
        m_Eye.x += move.x;
        m_Eye.z += move.y;
        if (grabbing)
            return;
        // Follow the mountain: what the ground under the view rose or fell by, softly.
        f64 rise = 0.0;
        if (glm::length(move) > 1e-9)
        {
            const f64 reach = m_Distance * std::cos(m_Pitch);
            rise = GroundUnderView(m_Eye, reach, world) - GroundUnderView(before, reach, world);
        }
        const f64 target = before.y + m_PendingLift;
        m_Eye.y = Follow(before.y, target, target + rise, dt, kLiftSettle);
        m_PendingLift = target + rise - m_Eye.y;
        if (std::abs(m_PendingLift) < 1e-4)
            m_PendingLift = 0.0;
        if (m_Anchor)
            *m_Anchor += m_Eye - before;
    }

    f64 StrategyCameraRig::Floor(const glm::dvec3& eye, const StrategyCameraLens& lens, const StrategyCameraWorld& world)
    {
        const f64 radius = lens.NearRadius;
        f64 floor = std::numeric_limits<f64>::lowest();
        if (const auto contact = world.Ground({ static_cast<f32>(eye.x), static_cast<f32>(eye.z) }, lens.NearRadius))
            floor = static_cast<f64>(*contact) + kClearance;
        for (const auto& box : world.Obstacles)
        {
            // Over the box, and a slope away from it, so the camera rises before it gets there.
            const glm::dvec2 outside{ std::max(0.0, std::abs(eye.x - box.Center.x) - box.HalfSize.x),
                                      std::max(0.0, std::abs(eye.z - box.Center.z) - box.HalfSize.z) };
            const f64 away = std::max(0.0, glm::length(outside) - radius - kClearance);
            floor = std::max(floor, static_cast<f64>(box.Center.y + box.HalfSize.y) + radius + kClearance - kObstacleSlope * away);
        }
        return floor;
    }

    void StrategyCameraRig::Show(const StrategyCameraLens& lens, const StrategyCameraWorld& world)
    {
        const auto clear = [&](const glm::dvec3& eye)
        { return eye.y >= Floor(eye, lens, world); };
        m_ShownEye = m_Eye;
        m_ShownPitch = m_Pitch;
        m_Raised = !clear(m_Eye);
        if (!m_Raised)
            return;

        // Tilt up round what the camera looks at, or holds, by as little as it takes. That place
        // keeps its position on the screen.
        const glm::dvec3 pivot = m_Anchor ? *m_Anchor : Focus();
        const glm::dvec3 seen = ToCamera(AxesOf(m_Yaw, m_Pitch), m_Eye, pivot);
        const auto at = [&](const f64 pitch)
        { return EyeFor(AxesOf(m_Yaw, pitch), pivot, seen); };
        constexpr u32 kSteps = 12;
        f64 blocked = m_Pitch;
        for (u32 step = 1; step <= kSteps; ++step)
        {
            f64 open = m_Pitch + (kMaxPitch - m_Pitch) * static_cast<f64>(step) / static_cast<f64>(kSteps);
            if (!clear(at(open)))
            {
                blocked = open;
                continue;
            }
            for (u32 halving = 0; halving < 14; ++halving)
            {
                if (const f64 middle = 0.5 * (blocked + open); clear(at(middle)))
                    open = middle;
                else
                    blocked = middle;
            }
            m_ShownPitch = open;
            m_ShownEye = at(open);
            return;
        }
        // Nothing on the way up is clear: straight up from the steepest view.
        m_ShownPitch = kMaxPitch;
        m_ShownEye = at(kMaxPitch);
        m_ShownEye.y = std::max(m_ShownEye.y, Floor(m_ShownEye, lens, world));
    }

    const StrategyCameraPose& StrategyCameraRig::Step(const f32 dt, const StrategyCameraIntent& intent, const StrategyCameraLens& lens,
                                                      const StrategyCameraWorld& world)
    {
        const f64 seconds = dt;
        ChooseAnchor(intent, lens, world);

        const auto move = [&](const StrategyCameraIntent& wanted)
        {
            const glm::dvec3 focus = Focus();
            const f64 zoom = MoveRoundAnchor(seconds, wanted);
            // Zooming out may not carry the view off the map; turning round a place near its edge may.
            MoveOverGround(seconds, wanted, lens, world, zoom > 1e-12 ? focus : Focus());
            Show(lens, world);
            return zoom;
        };
        const StrategyCameraRig before = *this;
        if (const f64 zoom = move(intent);
            zoom < -1e-12 && m_Raised && m_ShownPitch - m_Pitch > kMostRaise && m_ShownPitch > before.m_ShownPitch)
        {
            // Nearer would press the camera into the ground: zooming in ends here, the rest goes on.
            *this = before;
            m_PendingZoom = 0.0;
            StrategyCameraIntent rest = intent;
            rest.WheelZoom = 0.0f;
            rest.ZoomRate = 0.0f;
            (void)move(rest);
        }

        const bool turning = std::abs(m_TargetYaw - m_Yaw) > kSettled || std::abs(m_TargetPitch - m_Pitch) > kSettled ||
                             std::abs(intent.TurnRate) > 0.0f;
        const bool zooming = std::abs(m_PendingZoom) > 0.0 || std::abs(intent.ZoomRate) > 0.0f;
        const bool gliding = glm::length(m_Velocity) > 0.0 || std::abs(m_PendingLift) > 0.0;
        if (m_Held == StrategyCameraGesture::None && !turning && !zooming)
        {
            m_Anchor.reset();
            m_AnchorOwner = AnchorOwner::None;
            if (!gliding)
                Commit();
        }
        if (!zooming && !m_Raised)
        {
            // How far away the middle of the view really is. It moves nothing; the next movement's
            // speed and tilt follow it. Limited by the height, for a camera on a ridge.
            const auto axes = AxesOf(m_Yaw, m_Pitch);
            if (auto distance = CastRay(world, m_Eye, axes.Forward))
            {
                if (const auto ground = world.Ground({ static_cast<f32>(m_Eye.x), static_cast<f32>(m_Eye.z) }, 0.0f))
                    distance = std::min(*distance, 8.0 * (m_Eye.y - static_cast<f64>(*ground)));
                const f64 seen = std::log(std::clamp(*distance, static_cast<f64>(m_Settings.MinDistance), static_cast<f64>(m_Settings.MaxDistance)));
                m_Distance = std::exp(Follow(std::log(m_Distance), seen, seen, seconds, kDistanceSettle));
            }
        }

        // One turn is as good as another; small numbers keep their precision.
        if (std::abs(m_Yaw) > glm::pi<f64>())
        {
            const f64 turns = std::round(m_Yaw / glm::two_pi<f64>()) * glm::two_pi<f64>();
            m_Yaw -= turns;
            m_TargetYaw -= turns;
        }
        m_Pose = { glm::vec3(m_ShownEye), { static_cast<f32>(-m_ShownPitch), static_cast<f32>(m_Yaw), 0.0f } };
        return m_Pose;
    }
} // namespace OloEngine
