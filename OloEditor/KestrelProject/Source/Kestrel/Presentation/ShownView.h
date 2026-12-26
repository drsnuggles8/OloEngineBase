#pragma once

// Where the player sees the mountain from: picture mode's camera while it is on (#2183), else the
// game's own. What is drawn by its distance to the eye (signs, piste marks, how people move at a
// station) asks here. What a save holds asks the game's camera instead (KestrelWeather.cpp).

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <optional>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::ShownView
{
    // The eye in absolute metres. Nothing without a camera, or for one with no finite place.
    [[nodiscard]] std::optional<glm::vec3> Eye(const OloEngine::Scene& scene);
} // namespace Kestrel::ShownView
