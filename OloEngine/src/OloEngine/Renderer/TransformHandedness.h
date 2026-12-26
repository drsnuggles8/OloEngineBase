#pragma once

#include <glm/glm.hpp>

namespace OloEngine
{
    // A transform with an odd number of negative scales turns the winding of every
    // triangle round, so rasterization takes the outside of the mesh for its back.
    //
    // A draw answers it by culling the OTHER side and leaves the front-face winding
    // alone: the shaders' oloIsBackFace (include/SurfaceFacing.glsl) already reads
    // gl_FrontFacing together with this same determinant, and would be wrong twice if
    // the winding were turned as well (issue #2234).
    [[nodiscard]] inline bool MirrorsWinding(const glm::mat4& objectToWorld)
    {
        return glm::determinant(glm::mat3(objectToWorld)) < 0.0f;
    }
} // namespace OloEngine
