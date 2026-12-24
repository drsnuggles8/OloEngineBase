#pragma once

// A strategy camera that moves around the place the player points at (issue #2205).
//
// One idea carries every movement: an ANCHOR, a point on the ground (or a building) that keeps its
// place on the screen. Turning and tilting rotate the camera round it, zooming moves the camera
// along the line to it, and pulling the ground slides the camera until the anchor lies under the
// pointer again. Whatever the turn or the zoom, the anchor keeps its position in the camera's own
// frame, so it cannot drift on the screen.
//
// Every movement that settles is the exact solution of its equation over the frame, never "a share
// of the rest per frame", so the path is the same at 30, 60 and 144 frames a second.
//
// Pure math over a ground query: no scene, no input, no window. StrategyCameraControls turns input
// into intents, StrategyCameraDriver runs both once per displayed frame.

#include "OloEngine/Core/Base.h"

#include <functional>
#include <glm/glm.hpp>
#include <optional>
#include <span>

namespace OloEngine
{
    class JoltScene;

    // World XZ limits of the place the camera looks at, its distances from there, and the vertical
    // range ground is searched in. Metres, in the scene's frame.
    struct StrategyCameraSettings
    {
        glm::vec2 MinFocus{};
        glm::vec2 MaxFocus{};
        f32 MinDistance = 20.0f;
        f32 MaxDistance = 17000.0f;
        f32 GroundBottom = -100.0f;
        f32 GroundTop = 2000.0f;
    };

    struct StrategyCameraLens
    {
        f32 TanHalfFov = 0.41421356f; // vertical
        f32 Aspect = 16.0f / 9.0f;
        // Encloses the camera origin and the entire perspective near plane.
        f32 NearRadius = 0.66f;
    };

    struct StrategyCameraPose
    {
        glm::vec3 Position{};
        glm::vec3 Rotation{};
    };

    // An upright box the camera stays out of and can hold on to: a building, a lift station.
    struct StrategyCameraObstacle
    {
        glm::vec3 Center{};
        glm::vec3 HalfSize{};
    };

    // What the player holds. Turn: round the place under the pointer. Grab: the ground itself.
    enum class StrategyCameraGesture : u8
    {
        None,
        Turn,
        Grab,
    };

    struct StrategyCameraIntent
    {
        // The pointer as a share of the viewport, from its top left.
        glm::vec2 Pointer{ 0.5f };
        StrategyCameraGesture Gesture = StrategyCameraGesture::None;
        // Radians this frame: to the right, and down towards the map view.
        glm::vec2 Turn{};
        // Radians a second to the right, round the middle of the view.
        f32 TurnRate = 0.0f;
        // Right and forward over the ground, up to a length of 1.
        glm::vec2 PanRate{};
        // Natural log of the distance's change this frame, at the pointer; negative comes nearer.
        f32 WheelZoom = 0.0f;
        // The same per second, round the middle of the view.
        f32 ZoomRate = 0.0f;
    };

    // A point query (radius zero) returns the ground Y. A sphere query returns
    // the sphere centre at first contact when swept down from above.
    using StrategyGroundQuery = std::function<std::optional<f32>(glm::vec2 xz, f32 radius)>;
    // Metres from `origin` along the unit `direction` to the first thing in the way.
    using StrategyRayQuery = std::function<std::optional<f32>(glm::vec3 origin, glm::vec3 direction)>;

    struct StrategyCameraWorld
    {
        StrategyGroundQuery Ground;
        StrategyRayQuery Ray;
        std::span<const StrategyCameraObstacle> Obstacles;
    };

    [[nodiscard]] std::optional<f32> QueryStrategyGround(JoltScene& physics, glm::vec2 xz,
                                                         f32 radius, f32 bottom, f32 top);
    [[nodiscard]] std::optional<f32> QueryStrategyRay(JoltScene& physics, glm::vec3 origin, glm::vec3 direction);

    class StrategyCameraRig
    {
      public:
        // The tilt below the horizon the player can reach.
        static constexpr f32 kMinPitchDegrees = 15.0f;
        static constexpr f32 kMaxPitchDegrees = 85.0f;
        // A place further away than this many view distances is treated as if it were at that
        // distance: a pointer near the horizon must not throw the camera across the map.
        static constexpr f64 kFarthestAnchor = 4.0;
        static constexpr f64 kFarthestGrab = 2.5;
        // The camera keeps this far above what its near plane would touch.
        static constexpr f64 kClearance = 1.0;

        // Looks at `focus` from `distance` metres: a cut, everything at rest. `yaw` 0 looks along
        // -Z and grows to the left, `pitch` is the angle below the horizon; radians.
        void LookFrom(const StrategyCameraSettings& settings, const glm::vec3& focus, f32 yaw, f32 pitch, f32 distance);
        // `dt` is the time since the last displayed frame, above zero.
        const StrategyCameraPose& Step(f32 dt, const StrategyCameraIntent& intent, const StrategyCameraLens& lens,
                                       const StrategyCameraWorld& world);

        // Keep every stored position local when the scene shifts its transforms and bodies. The
        // positions given to LookFrom use the scene frame of the first call after it.
        void FollowOrigin(const glm::vec3& sceneOrigin);

        [[nodiscard]] const StrategyCameraPose& GetPose() const
        {
            return m_Pose;
        }
        // Metres to the place in the middle of the view, eased. The speed over the ground follows it.
        [[nodiscard]] f32 GetDistance() const
        {
            return static_cast<f32>(m_Distance);
        }
        // The place that keeps its position on the screen, while something turns or zooms.
        [[nodiscard]] std::optional<glm::vec3> GetAnchor() const
        {
            return m_Anchor ? std::optional<glm::vec3>(*m_Anchor) : std::nullopt;
        }
        [[nodiscard]] const StrategyCameraSettings& GetSettings() const
        {
            return m_Settings;
        }
        // Where a world point lies on the screen, as a share of the viewport from its top left.
        [[nodiscard]] static glm::dvec2 Project(const StrategyCameraPose& pose, const StrategyCameraLens& lens, const glm::dvec3& point);

      private:
        // Who chose the anchor. Held gestures outrank the wheel, the wheel outranks the keys.
        enum class AnchorOwner : u8
        {
            None,
            Keys,
            Wheel,
            Held,
        };

        [[nodiscard]] glm::dvec3 Focus() const;
        [[nodiscard]] glm::dvec3 PointerRay(glm::vec2 pointer, const StrategyCameraLens& lens) const;
        [[nodiscard]] static std::optional<f64> CastRay(const StrategyCameraWorld& world, const glm::dvec3& origin, const glm::dvec3& direction);
        [[nodiscard]] glm::dvec3 PickAnchor(glm::vec2 pointer, const StrategyCameraLens& lens, const StrategyCameraWorld& world) const;
        void BeginGrab(glm::vec2 pointer, const StrategyCameraLens& lens, const StrategyCameraWorld& world);
        void ChooseAnchor(const StrategyCameraIntent& intent, const StrategyCameraLens& lens, const StrategyCameraWorld& world);
        // Take the pose that was shown as the camera's own: before a new movement starts from it.
        void Commit();
        // Turn, tilt and zoom round the anchor. Returns the zoom applied, as a natural log.
        f64 MoveRoundAnchor(f64 dt, const StrategyCameraIntent& intent);
        // `allowed` is a place the view may be at though it lies outside the limits.
        void MoveOverGround(f64 dt, const StrategyCameraIntent& intent, const StrategyCameraLens& lens,
                            const StrategyCameraWorld& world, const glm::dvec3& allowed);
        [[nodiscard]] f64 GroundUnderView(const glm::dvec3& eye, f64 reach, const StrategyCameraWorld& world) const;
        // The lowest the camera may be over a place.
        [[nodiscard]] static f64 Floor(const glm::dvec3& eye, const StrategyCameraLens& lens, const StrategyCameraWorld& world);
        // The camera's own pose, raised round what it looks at until it is clear of the ground.
        void Show(const StrategyCameraLens& lens, const StrategyCameraWorld& world);

        [[nodiscard]] f64 NaturalPitch(f64 logDistance) const;
        [[nodiscard]] f64 PitchAt(f64 logDistance) const;
        [[nodiscard]] f64 TiltFor(f64 pitch, f64 logDistance) const;

        StrategyCameraSettings m_Settings;
        glm::dvec3 m_Eye{};
        f64 m_Yaw = 0.0;
        f64 m_TargetYaw = 0.0;
        f64 m_Pitch = 0.0;
        f64 m_TargetPitch = 0.0;
        f64 m_Distance = 1.0;
        // The zoom asked for and not reached yet, as a natural log.
        f64 m_PendingZoom = 0.0;
        // The player's own tilt: 0 the natural one for the distance, 1 straight down, -1 the flattest.
        f64 m_Tilt = 0.0;
        // Over the ground, in view distances a second, right and forward.
        glm::dvec2 m_Velocity{};
        // The height the camera still has to follow the mountain.
        f64 m_PendingLift = 0.0;

        std::optional<glm::dvec3> m_Anchor;
        AnchorOwner m_AnchorOwner = AnchorOwner::None;
        StrategyCameraGesture m_Held = StrategyCameraGesture::None;
        f64 m_GrabDistance = 0.0;
        glm::dvec2 m_GrabVelocity{};

        // What was shown: the camera's own pose, or that pose raised clear of the ground.
        glm::dvec3 m_ShownEye{};
        f64 m_ShownPitch = 0.0;
        bool m_Raised = false;
        StrategyCameraPose m_Pose;

        glm::vec3 m_SceneOrigin{};
        bool m_SceneOriginSampled = false;
    };
} // namespace OloEngine
