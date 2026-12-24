#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UUID.h"

namespace OloEngine
{
    class Scene;

    // Moves one camera at the display's rate (issue #2205).
    //
    // Scripts run on the fixed simulation step, and what they move is drawn between their last two
    // steps: right for the world, but a camera moved that way answers the mouse a step or two late
    // and turns unevenly on a fast monitor. A driver is stepped once per displayed frame, before
    // anything reads the camera, with the frame's own time, and its camera is drawn exactly where it
    // was put. It is presentation: it may write its camera's transform and nothing the simulation
    // reads.
    //
    // The scene owns its driver from SetViewDriver until the runtime stops; it is never copied,
    // serialized or saved.
    class SceneViewDriver
    {
      public:
        virtual ~SceneViewDriver() = default;
        // `frameSeconds` is the time since the last displayed frame; 0 or less on a frame without
        // one. Called while the scene is paused too, so a driver can give back what it holds.
        virtual void StepView(Scene& scene, f32 frameSeconds) = 0;
        // The camera entity it moves.
        [[nodiscard]] virtual UUID GetCamera() const = 0;
    };
} // namespace OloEngine
