#pragma once

// Where the camera is while it follows somebody (issue #2370): behind them and a little above, or
// at their eyes. Pure math over what stands around: no scene, no input, no window. FollowCamera
// says where they are and draws the result.
//
// Up to kCalmMetresPerSecond, as people ski and lifts run at the pace of life, they keep their place
// in the picture to the millimetre. At the clock's faster speeds they cross the valley in a blink:
// then the camera draws back, comes after them softly and keeps its direction.
//
// Every movement that settles is an exact solution over the frame, so the path is the same at every
// frame rate. Absolute world metres; a yaw of 0 looks along -Z and grows to the left, a pitch is
// the angle below the horizon (the strategy camera's, StrategyCameraRig.h).

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <optional>
#include <span>

namespace Kestrel::Follow
{
    enum class View : u8
    {
        Behind,
        Eyes,
    };

    // Who or what is followed, as it is drawn this frame.
    struct Subject
    {
        glm::vec3 At{ 0.0f };                // its foot
        glm::vec3 Looks{ 0.0f, 0.0f, 1.0f }; // where it faces
        f32 Middle = 1.2f;                   // metres above At, the place the camera looks at
        glm::vec2 Eyes{ 0.3f, 1.55f };       // metres ahead of At and above it, just before the face
        f32 Usual = 6.0f;                    // the distance behind it at first
        f32 Nearest = 2.2f;
        f32 Above = 0.26f; // radians the camera is above the line behind it
        f32 Aside = 0.0f;  // and to the left of it; the eyes, as many metres
    };

    // What the player's hands did since the last frame (StrategyCameraIntent's signs).
    struct Hands
    {
        glm::vec2 Turn{ 0.0f }; // radians: to the right, and down towards the map view
        f32 Zoom = 0.0f;        // natural log of the distance's change; negative comes nearer
    };

    // An upright box turned about the vertical axis: Heading 0 has its Z along the world's.
    struct Box
    {
        glm::vec3 Centre{ 0.0f };
        glm::vec3 Half{ 0.0f };
        f32 Heading = 0.0f;
    };

    // A spruce: a cone from its foot to its tip.
    struct Cone
    {
        glm::vec3 Foot{ 0.0f };
        f32 Height = 0.0f;
        f32 Radius = 0.0f;
    };

    struct Around
    {
        std::function<std::optional<f32>(glm::vec2)> Ground; // nothing off the map
        std::span<const Box> Boxes;
        std::span<const Cone> Trees;
        std::span<const glm::vec3> Heads; // the feet of everybody else near the camera
    };

    struct Pose
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        f32 Pitch = 0.0f;

        [[nodiscard]] glm::quat Orientation() const;
        [[nodiscard]] glm::vec3 Forward() const;
    };

    // From one to the other, the shorter way round.
    [[nodiscard]] Pose Between(const Pose& from, const Pose& to, f32 share);

    // The place, or the next one above it that is over the ground and in no tree or building. Whatever is shown goes
    // through this last: each other correction may end in something else.
    [[nodiscard]] glm::vec3 ClearOf(glm::vec3 at, const Around& around);

    class Rig
    {
      public:
        static constexpr f32 kCalmMetresPerSecond = 30.0f;
        static constexpr f32 kFarthestMetres = 4000.0f;
        static constexpr f32 kFarthestChosen = 300.0f;
        static constexpr f32 kClearMetres = 0.7f; // from the ground, and what the near plane would cut

        // From here on with this one, from behind, where they face.
        void Begin(const Subject& subject);
        // `subject` is empty while they are out of sight (in a hut): the camera waits behind where they were.
        const Pose& Step(f32 dt, const Subject* subject, const Hands& hands, const Around& around);

        void Show(View view);
        [[nodiscard]] View Shown() const
        {
            return m_View;
        }
        // At their eyes only as long as nobody would get sick of it; else from behind until it is slower.
        [[nodiscard]] bool IsTooFastForEyes() const
        {
            return m_TooFast;
        }
        [[nodiscard]] const Pose& Get() const
        {
            return m_Pose;
        }
        // The place on them that the camera looks at.
        [[nodiscard]] glm::vec3 Place() const
        {
            return m_Subject.At + glm::vec3(0.0f, m_Middle, 0.0f);
        }
        // Metres a second of the player's own time, smoothed.
        [[nodiscard]] f32 Speed() const
        {
            return m_Speed;
        }
        [[nodiscard]] f32 Distance() const
        {
            return m_Distance;
        }

      private:
        void Move(f32 dt, const Subject* subject);
        void Turn(f32 dt, const Hands& hands);
        // Never lost: they are always well inside the picture.
        void KeepInPicture();
        [[nodiscard]] Pose FromBehind(f32 dt, const Around& around);
        [[nodiscard]] Pose FromTheEyes() const;
        // Nothing is right before their face.
        [[nodiscard]] bool EyesAreFree(const Around& around) const;
        // The steepest the camera must look down to see the place over the ground between.
        [[nodiscard]] f32 PitchOverGround(const glm::vec3& place, f32 yaw, f32 pitch, f32 distance, const Around& around) const;
        // How much of the way back from the place is free of trees and walls, metres.
        [[nodiscard]] f32 FreeBehind(const glm::vec3& place, const glm::vec3& back, f32 distance, const Around& around) const;
        // The lowest the camera may be at a place; `overAll`: with room round trees and houses, not only out of them.
        [[nodiscard]] static std::optional<f32> Floor(const glm::vec3& at, const Around& around, bool overAll);

        Subject m_Subject;
        View m_View = View::Behind;
        Pose m_Pose;

        f32 m_Speed = 0.0f;
        glm::vec3 m_Behind{ 0.0f }; // how far the camera's own place is behind theirs, at high speed
        f32 m_Yaw = 0.0f;           // the way they go
        f32 m_Slope = 0.0f;         // the same, above the horizon
        f32 m_FaceYaw = 0.0f;
        glm::vec2 m_Eyes{ 0.0f };
        f32 m_Middle = 0.0f;
        f32 m_Above = 0.0f;
        f32 m_Aside = 0.0f;

        f32 m_Chosen = 6.0f; // by the wheel
        f32 m_Distance = 6.0f;
        glm::vec2 m_BehindTurn{ 0.0f }, m_EyesTurn{ 0.0f };
        f32 m_Steeper = 0.0f; // than asked for, to see over the ground
        f32 m_Free = 1.0f;    // the share of the distance with nothing in the way
        f32 m_Lift = 0.0f;
        f32 m_AtEyes = 0.0f; // 0 from behind, 1 at their eyes
        bool m_TooFast = false;
        f32 m_Shut = 0.0f; // seconds until their eyes, which a wall was before, are tried again
    };
} // namespace Kestrel::Follow
