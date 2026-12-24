#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

namespace Kestrel::Construction
{
    // One level pad: what the preview draws and the price counts.
    struct GroundPad
    {
        // The level ground, a rectangle along the parcel's axes: the whole cells
        // the footprint and its margin touch.
        glm::vec2 Center{ 0.0f };
        glm::vec2 Size{ 0.0f };
        glm::vec2 AxisX{ 1.0f, 0.0f }; // the unit direction Size.x runs along
        f32 Level = 0.0f;              // world height
        f64 Cut = 0.0;                 // the deepest cut and highest fill inside the margin, metres
        f64 Fill = 0.0;
        // The cubic metres of cut and fill the footprint, its margin and the banks
        // around them need. Measured on the ground's surface, not on the height
        // field's posts: the posts are up to 9.8 m apart, so the ground they level
        // reaches past what the building needs, and the price must not depend on
        // how fine the field is.
        f64 Moved = 0.0;
    };
} // namespace Kestrel::Construction
