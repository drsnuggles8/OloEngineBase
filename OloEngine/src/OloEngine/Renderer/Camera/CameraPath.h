#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <optional>
#include <span>

// Camera poses and the paths between them, for everything that moves a camera along a plan: a
// game's picture mode and the play-and-film check (tests/Rendering/Film) use the same math, so
// a flight a player made can be filmed again without a window.
//
// Positions are absolute world metres. Yaw and pitch are the editor camera's: yaw 0 looks along
// -Z and grows to the right, pitch is positive looking down. Positive roll
// lowers the camera's right side.
namespace OloEngine::CameraPath
{
    struct Pose
    {
        glm::vec3 Position{ 0.0f };
        f32 YawDegrees = 0.0f;
        f32 PitchDegrees = 0.0f;
        f32 RollDegrees = 0.0f;
    };

    // The unit vector yaw and pitch look along.
    [[nodiscard]] glm::vec3 Forward(f32 yawDegrees, f32 pitchDegrees);
    // The camera's world rotation: it looks along its own -Z.
    [[nodiscard]] glm::quat Orientation(const Pose& pose);
    // The pose at `from` that looks at `at`, without roll. Straight up or down keeps yaw 0; the
    // same point keeps the whole pose level.
    [[nodiscard]] Pose LookingAt(const glm::vec3& from, const glm::vec3& at);
    // From one angle to another the short way round.
    [[nodiscard]] f32 LerpAngle(f32 from, f32 to, f32 t);

    // One place a flight passes. Lens values travel with it.
    struct Point
    {
        Pose At;
        f32 FovDegrees = 45.0f;
        f32 FocusMetres = 50.0f;
    };

    // The terrain's height at a place; nullopt where there is none.
    using GroundHeight = std::function<std::optional<f32>(f32 x, f32 z)>;
    // Where a straight way over the terrain (x, z) crosses the lines between its cells: metres from
    // `from`, in any order. Between two of them the height is bilinear, so what is said about the
    // ground there is exact. Without it the ground is measured every half metre.
    using GroundLines = std::function<void(glm::dvec2 from, glm::dvec2 to, TArray<f64>& metres)>;

    // The most the ground is over the straight way, in metres (negative: it stays under it);
    // nullopt when there is none anywhere on it.
    [[nodiscard]] std::optional<f32> HighestOver(const glm::vec3& from, const glm::vec3& to, const GroundHeight& ground, const GroundLines& lines = {});
    // The share of the way, 0 to 1, at which it first meets the ground; nullopt when it does not
    // before its end or the ground's.
    [[nodiscard]] std::optional<f32> FirstGroundOn(const glm::vec3& from, const glm::vec3& to, const GroundHeight& ground, const GroundLines& lines = {});

    // A flight through its points with no corner and no jump in speed.
    //
    // The path is a centripetal Catmull-Rom curve, which passes every point and neither loops nor
    // overshoots between close ones. It is measured, and travelled by distance: the speed is the
    // same everywhere except a soft start and stop, however far apart the points are and however
    // much it climbs over a ridge. The angles and the lens change without a jerk. Two points at one
    // place (a pure turn) count as a step of kTurnMetres, so the camera turns there.
    class Flight
    {
      public:
        static constexpr f32 kTurnMetres = 10.0f;
        // The share of the time the start and the stop each take.
        static constexpr f32 kEase = 0.15f;

        Flight() = default;
        // At least two finite points; anything else makes an empty flight. With `ground`, the
        // path is lifted to stay `clearance` metres above it, beginning well before a ridge, and
        // does not swing out over the edge of the ground: between two points that have ground
        // the curve is drawn in, to the straight line at most.
        explicit Flight(std::span<const Point> points, const GroundHeight& ground = {}, f32 clearance = 0.0f, const GroundLines& lines = {});

        [[nodiscard]] bool IsEmpty() const
        {
            return m_Points.Num() < 2;
        }
        // Metres along the path.
        [[nodiscard]] f32 Length() const;
        // Where the flight is at `t` of its time, 0 to 1. Not for an empty flight.
        [[nodiscard]] Point At(f32 t) const;
        // Where along the path (0 to 1) a flight is at `t` of its time: monotone, 0 at 0, 1 at 1.
        [[nodiscard]] static f32 Ease(f32 t);

      private:
        struct Sample
        {
            f32 Distance = 0.0f;
            f32 Parameter = 0.0f; // point index plus the fraction to the next
            f32 Lift = 0.0f;
        };
        [[nodiscard]] glm::vec3 PositionAt(f32 parameter) const;
        [[nodiscard]] f32 Smooth(f32 distance, f32 (*value)(const Point&)) const;
        void StayOver(const GroundHeight& ground);
        // The samples' distances along the path, its lift included.
        void Measure();
        // Whether anything had to be lifted.
        [[nodiscard]] bool LiftAbove(const GroundHeight& ground, f32 clearance, const GroundLines& lines);

        TArray<Point> m_Points; // yaw unwrapped, so the short way is a plain difference
        TArray<f32> m_Swing;    // per span: 1 the whole curve, 0 the straight line
        TArray<Sample> m_Samples;
    };

    // The camera on a level circle round `centre`, looking at it: `radius` metres away on the
    // ground plan and `height` metres above it.
    [[nodiscard]] Pose OnCircle(const glm::vec3& centre, f32 radius, f32 height, f32 bearingDegrees);
    // The bearing OnCircle needs to be at `from`: the way from the centre to it.
    [[nodiscard]] f32 BearingFrom(const glm::vec3& centre, const glm::vec3& from);
} // namespace OloEngine::CameraPath
