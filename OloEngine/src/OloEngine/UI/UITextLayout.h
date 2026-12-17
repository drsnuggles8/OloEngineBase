#pragma once

#include "OloEngine/Core/Base.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine::UITextLayout
{
    // DrawString normalizes ascender to descender to one local unit, Y up.
    // The UI's baseline and requested height are already in display pixels.
    [[nodiscard]] inline glm::mat4 GlyphTransform(glm::vec2 baseline, f32 pixelHeight)
    {
        return glm::translate(glm::mat4(1.0f), { baseline.x, baseline.y, 0.0f }) *
               glm::scale(glm::mat4(1.0f), { pixelHeight, -pixelHeight, 1.0f });
    }
} // namespace OloEngine::UITextLayout
