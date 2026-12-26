#include "OloEnginePCH.h"

#include "Kestrel/Picture/PictureCamera.h"

#include "OloEngine/Math/Math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace Kestrel::Picture
{
    using namespace OloEngine;

    namespace
    {
        // The camera travels about its height above the ground in this many seconds: slow among
        // people, quick over the valley.
        constexpr f32 kHeightsPerSecond = 0.6f;
        constexpr f32 kSlowest = 4.0f;
        constexpr f32 kFastest = 700.0f;
        constexpr f32 kFastFactor = 4.0f;
        constexpr f32 kSlowFactor = 0.2f;
        // How long the speed takes to follow the keys (the time constant).
        constexpr f32 kEaseSeconds = 0.15f;
        constexpr f32 kLensPerNotch = 0.92f;
        // The ground is looked at this far round the camera, so a steep bank beside it counts.
        constexpr f32 kReach = 1.0f;
        constexpr f32 kFarthestLook = 30'000.0f;
    } // namespace

    PictureCamera::PictureCamera(CameraPath::GroundHeight ground)
        : m_Ground(std::move(ground))
    {
    }

    std::optional<f32> PictureCamera::Ground(const f32 x, const f32 z) const
    {
        const auto height = m_Ground ? m_Ground(x, z) : std::nullopt;
        return height && std::isfinite(*height) ? height : std::nullopt;
    }

    std::optional<f32> PictureCamera::Floor(const f32 x, const f32 z) const
    {
        const auto here = Ground(x, z);
        if (!here)
            return std::nullopt;
        f32 highest = *here;
        for (const glm::vec2 at : { glm::vec2(kReach, 0.0f), glm::vec2(-kReach, 0.0f), glm::vec2(0.0f, kReach), glm::vec2(0.0f, -kReach) })
            highest = std::max(highest, Ground(x + at.x, z + at.y).value_or(highest));
        return highest + kClearanceMetres;
    }

    glm::vec3 PictureCamera::Allowed(const glm::vec3& from, glm::vec3 to) const
    {
        if (!m_Ground)
            return to;
        auto floor = Floor(to.x, to.z);
        if (!floor)
        {
            // Off the map: along its edge, or not at all.
            if (const auto alongX = Floor(to.x, from.z))
            {
                to.z = from.z;
                floor = alongX;
            }
            else if (const auto alongZ = Floor(from.x, to.z))
            {
                to.x = from.x;
                floor = alongZ;
            }
            else
            {
                to.x = from.x;
                to.z = from.z;
                floor = Floor(from.x, from.z);
            }
        }
        to.y = std::min(to.y, kCeilingMetres);
        if (floor)
            to.y = std::max(to.y, *floor);
        return to;
    }

    void PictureCamera::Place(const CameraPath::Point& pose)
    {
        m_Now = pose;
        m_Velocity = glm::vec3(0.0f);
        m_Centre.reset();
        m_Turning = 0.0f;
        SetFov(pose.FovDegrees);
        SetRoll(pose.At.RollDegrees);
        SetFocus(pose.FocusMetres);
        m_Now.At.PitchDegrees = std::clamp(m_Now.At.PitchDegrees, -kMaxPitch, kMaxPitch);
        if (!m_Ground)
            return;
        const glm::vec3 way = CameraPath::Forward(m_Now.At.YawDegrees, m_Now.At.PitchDegrees);
        constexpr f32 kStep = 25.0f;
        for (f32 along = 0.0f; along <= kFarthestLook; along += kStep)
        {
            const glm::vec3 at = pose.At.Position + way * along;
            if (const auto floor = Floor(at.x, at.z); floor && at.y <= kCeilingMetres)
            {
                m_Now.At.Position = { at.x, std::max(at.y, *floor), at.z };
                return;
            }
        }
        // It looks past the map altogether: keep the place, only not under it, or from outside the
        // map the nearest one on it.
        const glm::vec3 from = Floor(pose.At.Position.x, pose.At.Position.z) ? pose.At.Position : NearestOnMap(pose.At.Position);
        m_Now.At.Position = Allowed(from, from);
    }

    glm::vec3 PictureCamera::NearestOnMap(const glm::vec3& from) const
    {
        constexpr u32 kWays = 64;
        for (f32 away = 5.0f; away <= kFarthestLook; away *= 1.03f)
        {
            for (u32 i = 0; i < kWays; ++i)
            {
                const glm::vec3 at = from + away * CameraPath::Forward(360.0f * static_cast<f32>(i) / static_cast<f32>(kWays), 0.0f);
                if (Floor(at.x, at.z))
                    return at;
            }
        }
        return from; // there is no ground at all, so nothing to keep to
    }

    void PictureCamera::Put(const CameraPath::Point& pose)
    {
        const glm::vec3 from = m_Now.At.Position;
        m_Now = pose;
        m_Velocity = glm::vec3(0.0f);
        auto& at = m_Now.At.Position;
        if (const auto ground = Ground(at.x, at.z))
            at.y = std::max(at.y, *ground + 0.5f * kClearanceMetres);
        else
            at = Allowed(from, at);
    }

    void PictureCamera::SetFov(const f32 degrees)
    {
        m_Now.FovDegrees = std::isfinite(degrees) ? std::clamp(degrees, kMinFov, kMaxFov) : 45.0f;
    }

    void PictureCamera::SetRoll(const f32 degrees)
    {
        m_Now.At.RollDegrees = std::isfinite(degrees) ? std::clamp(degrees, -45.0f, 45.0f) : 0.0f;
    }

    void PictureCamera::SetFocus(const f32 metres)
    {
        m_Now.FocusMetres = std::isfinite(metres) ? std::clamp(metres, 0.5f, 20'000.0f) : 50.0f;
    }

    void PictureCamera::Step(const CameraInput& input, const f32 seconds)
    {
        if (!std::isfinite(seconds) || seconds < 0.0f)
            return;
        if (std::abs(input.LensNotches) > 0.0f)
            SetFov(m_Now.FovDegrees * std::pow(kLensPerNotch, input.LensNotches));
        if (m_Centre)
            StepRound(input, seconds);
        else
            StepFree(input, seconds);
    }

    void PictureCamera::StepFree(const CameraInput& input, const f32 seconds)
    {
        auto& pose = m_Now.At;
        pose.YawDegrees = std::remainder(pose.YawDegrees + input.LookDegrees.x, 360.0f);
        pose.PitchDegrees = std::clamp(pose.PitchDegrees + input.LookDegrees.y, -kMaxPitch, kMaxPitch);

        const f32 height = pose.Position.y - Ground(pose.Position.x, pose.Position.z).value_or(0.0f);
        f32 speed = std::clamp(height * kHeightsPerSecond, kSlowest, kFastest);
        if (input.Fast)
            speed *= kFastFactor;
        if (input.Slow)
            speed *= kSlowFactor;
        const glm::vec3 right = CameraPath::Forward(pose.YawDegrees + 90.0f, 0.0f);
        glm::vec3 wanted = right * input.Move.x + glm::vec3(0.0f, input.Move.y, 0.0f) +
                           CameraPath::Forward(pose.YawDegrees, pose.PitchDegrees) * input.Move.z;
        if (const f32 length = glm::length(wanted); length > 1.0f)
            wanted /= length;
        const f32 follow = 1.0f - std::exp(-seconds / kEaseSeconds);
        m_Velocity += (wanted * speed - m_Velocity) * follow;
        if (glm::length(m_Velocity) < 1.0e-3f)
            m_Velocity = glm::vec3(0.0f);
        pose.Position = Allowed(pose.Position, pose.Position + m_Velocity * seconds);
    }

    void PictureCamera::Hold(const glm::vec3& centre, const f32 distance)
    {
        if (!Math::IsFinite(centre))
            return;
        const glm::vec3 way = m_Now.At.Position - centre;
        m_Centre = centre;
        m_Distance = std::clamp(distance > 0.0f ? distance : glm::length(way), kMinDistance, kMaxDistance);
        m_Bearing = CameraPath::BearingFrom(centre, m_Now.At.Position);
        m_Elevation = std::clamp(glm::degrees(std::atan2(way.y, std::hypot(way.x, way.z))), -10.0f, 85.0f);
        m_Velocity = glm::vec3(0.0f);
        StepRound({}, 0.0f);
    }

    void PictureCamera::MoveCentre(const glm::vec3& centre)
    {
        if (!m_Centre || !Math::IsFinite(centre))
            return;
        m_Centre = centre;
        StepRound({}, 0.0f);
    }

    void PictureCamera::StepRound(const CameraInput& input, const f32 seconds)
    {
        m_Bearing = std::remainder(m_Bearing + m_Turning * seconds - input.LookDegrees.x, 360.0f);
        m_Elevation = std::clamp(m_Elevation + input.LookDegrees.y, -10.0f, 85.0f);
        const f32 rate = input.Fast ? 2.0f : input.Slow ? 0.25f
                                                        : 0.8f;
        m_Distance = std::clamp(m_Distance * std::exp(-input.Move.z * rate * seconds), kMinDistance, kMaxDistance);

        const f32 elevation = glm::radians(m_Elevation);
        const auto wanted = CameraPath::OnCircle(*m_Centre, m_Distance * std::cos(elevation), m_Distance * std::sin(elevation), m_Bearing);
        const f32 roll = m_Now.At.RollDegrees;
        // Over rising ground the camera goes up and keeps looking at the centre.
        m_Now.At = CameraPath::LookingAt(Allowed(m_Now.At.Position, wanted.Position), *m_Centre);
        m_Now.At.RollDegrees = roll;
        SetFocus(glm::distance(m_Now.At.Position, *m_Centre));
    }

    void PictureCamera::Release()
    {
        m_Centre.reset();
        m_Turning = 0.0f;
        m_Velocity = glm::vec3(0.0f);
    }

    std::optional<f32> PictureCamera::DistanceToGround(const glm::vec3& forward) const
    {
        // Steps as long as half the height over the ground: short where the ray skims a slope.
        // Then halved between the last point above and the first below.
        const glm::vec3 from = m_Now.At.Position;
        f32 above = 0.0f;
        for (f32 along = 0.0f; along < kFarthestLook;)
        {
            const glm::vec3 at = from + forward * along;
            const auto ground = Ground(at.x, at.z);
            if (!ground)
                return std::nullopt;
            const f32 height = at.y - *ground;
            if (height <= 0.0f)
            {
                f32 low = above;
                f32 high = along;
                for (u32 i = 0; i < 24; ++i)
                {
                    const f32 middle = 0.5f * (low + high);
                    const glm::vec3 p = from + forward * middle;
                    (p.y > Ground(p.x, p.z).value_or(p.y) ? low : high) = middle;
                }
                return high;
            }
            above = along;
            along += std::max(0.5f, 0.5f * height);
        }
        return std::nullopt;
    }
} // namespace Kestrel::Picture
