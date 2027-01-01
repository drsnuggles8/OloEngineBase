#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace OloEngine
{
    // The camera precipitation is seen with, and what keeps it falling DOWN the picture
    // (PrecipitationSettings::FallsDownTheScreen, #2281).
    //
    // A particle at camera-space direction (x, y, 1) moves over the screen vertically by
    // velocity . (up - y * forward), divided by its depth. That is linear in y and free of x, so a
    // velocity that goes down at the lower and the upper edge of the view goes down everywhere in it.
    struct PrecipitationView
    {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Right{ 1.0f, 0.0f, 0.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
        glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
        f32 TanHalfFov = 0.0f; // vertical; 0: an orthographic view

        // From a camera's matrices. The projection may have either backend's Y direction.
        [[nodiscard]] static PrecipitationView FromMatrices(const glm::vec3& position, const glm::mat4& view, const glm::mat4& projection);

        // `up - y * forward` a few degrees below the picture's lower edge and above its upper one.
        [[nodiscard]] glm::vec3 LowerEdge() const;
        [[nodiscard]] glm::vec3 UpperEdge() const;
    };

    // `velocity`, turned towards or away from the camera as far as it takes to go down the screen at
    // both edges. It falls as fast as before. Particle_Simulate.comp has the same function.
    [[nodiscard]] glm::vec3 KeepFallingOnScreen(const glm::vec3& velocity, const glm::vec3& lowerEdge, const glm::vec3& upperEdge);

    // How particles go along with a camera that moved: p' = To + Turn * (p - From).
    struct PrecipitationCarry
    {
        glm::vec3 From{ 0.0f };
        glm::vec3 To{ 0.0f };
        glm::quat Turn{ 1.0f, 0.0f, 0.0f, 0.0f };

        [[nodiscard]] glm::vec3 Apply(const glm::vec3& at) const
        {
            return To + Turn * (at - From);
        }
    };

    // The camera flies, tilts and pulls back far faster than snow falls: particles that stood in the
    // world would shoot up the screen. They go along with the camera, except for a gentle movement past
    // it that does not lead up the screen, and except for its turning to the side.
    [[nodiscard]] PrecipitationCarry CarryWithCamera(const PrecipitationView& before, const PrecipitationView& now, f32 seconds);
} // namespace OloEngine
