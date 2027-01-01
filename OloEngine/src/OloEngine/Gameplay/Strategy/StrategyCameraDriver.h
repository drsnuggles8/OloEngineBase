#pragma once

// Runs a strategy camera at the display's rate (issue #2205): reads the player's hands, steps the
// rig over the scene's ground and writes the camera entity's transform, once per displayed frame.
//
// The script that owns the camera places it (LookFrom) and says each tick what belongs to it
// (Allow): only the game knows whether a panel lies under the pointer or a text field has the keys.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraControls.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/Scene/SceneViewDriver.h"

#include <span>

namespace OloEngine
{
    class StrategyCameraDriver final : public SceneViewDriver
    {
      public:
        explicit StrategyCameraDriver(UUID camera);
        // Gives the pointer back if a turn held it.
        ~StrategyCameraDriver() override;
        StrategyCameraDriver(const StrategyCameraDriver&) = delete;
        StrategyCameraDriver& operator=(const StrategyCameraDriver&) = delete;

        // The scene's strategy camera, if it has one.
        [[nodiscard]] static StrategyCameraDriver* Find(Scene& scene);
        // Looks at `focus` with the scene's strategy camera on `camera`, made on the first call: a
        // cut, everything at rest. False, changing nothing, when a value is not finite, the limits
        // are empty, or `camera` is not an unparented perspective camera of this scene.
        [[nodiscard]] static bool LookFrom(Scene& scene, UUID camera, const StrategyCameraSettings& settings, const glm::vec3& focus,
                                           f32 yaw, f32 pitch, f32 distance);

        // What belongs to the camera until the next call: the keys and the screen's edge, the
        // pointer (it is on the world and on no panel), and the wheel.
        void Allow(bool keyboard, bool pointerOnWorld, bool wheel, bool zoomKeys = true);
        // Lends the player's hands to something else that shows the scene (a view that follows
        // somebody): they are read as before and GetIntent says what they ask for, but this camera
        // stays where it is. The screen's edge asks for nothing meanwhile. Ends with TakeBack, and
        // with the next LookFrom, which puts the camera somewhere else.
        void Lend();
        [[nodiscard]] bool IsLent() const
        {
            return m_IsLent;
        }
        // What the player asked for on the last displayed frame; nothing in a pause.
        [[nodiscard]] const StrategyCameraIntent& GetIntent() const
        {
            return m_Intent;
        }
        // The camera is the player's own again and looks from there (LookFrom's values, in the
        // scene's frame). A button or key held down goes on working. False, changing nothing, when a
        // value is not finite.
        bool TakeBack(const glm::vec3& focus, f32 yaw, f32 pitch, f32 distance);

        // What the camera stays out of besides the physics bodies, in absolute positions. The
        // caller's `revision` says which state of its world they are, so it need not send them again.
        void SetObstacles(std::span<const StrategyCameraObstacle> obstacles, u64 revision);
        // The revision last sent; the largest u64 before the first time.
        [[nodiscard]] u64 GetObstacleRevision() const
        {
            return m_ObstacleRevision;
        }

        [[nodiscard]] StrategyCameraGesture GetGesture() const
        {
            return m_Controls.GetGesture();
        }
        // The view is being turned, with the mouse or a key.
        [[nodiscard]] bool IsTurning() const
        {
            return m_IsTurning;
        }
        // The pointer is held by a right-drag camera turn (past StrategyCameraControls' click threshold).
        [[nodiscard]] bool HoldsPointer() const
        {
            return m_Controls.HoldsPointer();
        }
        [[nodiscard]] const StrategyCameraRig& GetRig() const
        {
            return m_Rig;
        }

        void StepView(Scene& scene, f32 frameSeconds) override;
        [[nodiscard]] UUID GetCamera() const override
        {
            return m_Camera;
        }

        // The same step with a given sample, for tests that hold no mouse.
        void Step(Scene& scene, f32 frameSeconds, const StrategyCameraSample& sample, const StrategyCameraOptions& options);

      private:
        [[nodiscard]] StrategyCameraSample ReadInput(const Scene& scene) const;
        // Holds the pointer at `at` (viewport pixels) for a turn, or lets it go.
        void HoldPointer(const Scene& scene, const glm::vec2& at);
        void LetPointerGo();

        UUID m_Camera;
        StrategyCameraRig m_Rig;
        StrategyCameraControls m_Controls;
        StrategyCameraBindings m_Bindings;
        TArray<StrategyCameraObstacle> m_Obstacles;
        TArray<StrategyCameraObstacle> m_LocalObstacles;
        u64 m_ObstacleRevision = ~0ull;
        StrategyCameraIntent m_Intent;
        bool m_IsLent = false;
        bool m_Keyboard = false;
        bool m_ZoomKeys = true;
        bool m_PointerOnWorld = false;
        bool m_Wheel = false;
        bool m_IsTurning = false;
        // This camera's turn holds the pointer, so this camera lets it go.
        bool m_HoldsPointer = false;
    };
} // namespace OloEngine
