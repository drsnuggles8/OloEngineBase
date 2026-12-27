#pragma once

// The camera of KESTREL's picture mode (issue #2183): it flies freely over the mountain, turns
// round a place, follows a skier or a chair, and flies through places the player chose. It never
// goes under the ground or off the map. Pure pose math over a ground query: no scene, no window.
//
// Positions are absolute world metres; angles are CameraPath's.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Camera/CameraPath.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>

namespace Kestrel::Picture
{
    // What the player holds and turned since the last frame.
    struct CameraInput
    {
        glm::vec3 Move{ 0.0f };        // right, up, forward: -1 to 1
        glm::vec2 LookDegrees{ 0.0f }; // to the right, down
        f32 LensNotches = 0.0f;        // the wheel: a notch forward narrows the view
        bool Fast = false;
        bool Slow = false;
    };

    class PictureCamera
    {
      public:
        // The camera's eye stays this far above the ground, everywhere under it.
        static constexpr f32 kClearanceMetres = 1.6f;
        static constexpr f32 kCeilingMetres = 6000.0f; // absolute height
        static constexpr f32 kMinFov = 8.0f;
        static constexpr f32 kMaxFov = 100.0f;
        static constexpr f32 kMaxPitch = 89.0f;
        static constexpr f32 kMinDistance = 1.5f; // from what it turns round
        static constexpr f32 kMaxDistance = 20'000.0f;

        explicit PictureCamera(OloEngine::CameraPath::GroundHeight ground = {}, OloEngine::CameraPath::GroundLines lines = {});

        // Starts at `pose`. From outside the map or under the ground it comes in along the
        // direction it looks, so what was in the middle of the view still is. From outside and
        // looking past the map, it starts at the nearest place on it.
        void Place(const OloEngine::CameraPath::Point& pose);
        void Step(const CameraInput& input, f32 seconds);
        // Exactly there: a place on a flight, which keeps over the ground and clear of it by
        // itself. Only a rock or a hole between two of the flight's measurements is left: the
        // camera then stays above the one and slides along the edge of the other.
        void Put(const OloEngine::CameraPath::Point& pose);

        // ── Turning round a place, or something that moves ──────────────
        // Looks at `centre` from where it is now, and stays at that bearing and distance, or at
        // `distance` metres when that is not 0.
        void Hold(const glm::vec3& centre, f32 distance = 0.0f);
        // Where the centre is now, each frame. The input then turns the camera round it, and
        // forward and back change the distance.
        void MoveCentre(const glm::vec3& centre);
        // Degrees a second round the centre; 0 stands still.
        void SetTurning(f32 degreesPerSecond)
        {
            m_Turning = degreesPerSecond;
        }
        // Free again, where it is.
        void Release();
        [[nodiscard]] bool IsHolding() const
        {
            return m_Centre.has_value();
        }

        [[nodiscard]] const OloEngine::CameraPath::Point& Get() const
        {
            return m_Now;
        }
        void SetFov(f32 degrees);
        void SetRoll(f32 degrees);
        void SetFocus(f32 metres);

        // Metres to the ground along `forward` from the camera; nullopt when it meets none.
        [[nodiscard]] std::optional<f32> DistanceToGround(const glm::vec3& forward) const;
        [[nodiscard]] std::optional<f32> Ground(f32 x, f32 z) const;
        // The lowest the camera may be at a place: over the highest ground right round it.
        [[nodiscard]] std::optional<f32> Floor(f32 x, f32 z) const;

      private:
        void StepFree(const CameraInput& input, f32 seconds);
        void StepRound(const CameraInput& input, f32 seconds);
        // Slides along the map's edge instead of leaving it, and stays between floor and ceiling.
        [[nodiscard]] glm::vec3 Allowed(const glm::vec3& from, glm::vec3 to) const;

        [[nodiscard]] glm::vec3 NearestOnMap(const glm::vec3& from) const;

        OloEngine::CameraPath::GroundHeight m_Ground;
        OloEngine::CameraPath::GroundLines m_Lines;
        OloEngine::CameraPath::Point m_Now;
        glm::vec3 m_Velocity{ 0.0f }; // metres a second, eased so a recording has no jerks

        std::optional<glm::vec3> m_Centre;
        f32 m_Distance = 0.0f;
        f32 m_Bearing = 0.0f; // from the centre to the camera
        f32 m_Elevation = 0.0f;
        f32 m_Turning = 0.0f;
    };
} // namespace Kestrel::Picture
