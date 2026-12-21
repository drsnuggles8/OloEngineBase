#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/BoundingVolume.h"

#include <cmath>
#include <span>
#include <glm/glm.hpp>

namespace OloEngine
{
    // World bounds that hold a skinned mesh in the pose `palette` gives it, from
    // its REST-pose local box. The rest box alone does not: a raised arm leaves
    // it. A skinned vertex is sum_i w_i * B_i * v with the weights non-negative
    // and summing to one (AnimatedModel normalises them on import), so it lies
    // in the convex hull of the B_i * v, each inside the rest box transformed
    // by B_i. The union of those boxes holds it, plus the rest box itself (an
    // unweighted vertex takes the identity) and the model origin (an
    // out-of-range bone the shader drops leaves the weights summing to less
    // than one, pulling the vertex toward the origin). Conservative, never
    // tight: one bone's matrix moves the whole rest box. Every matrix is
    // affine. A non-finite input gives NoBounds (every view, the whole layer).
    //
    // The cached shadow cascades restore the texels a skinned caster's bounds
    // cover (#2091), so a pose outside them would leave its old depth behind.
    [[nodiscard]] inline BoundingBox SkinnedPoseBounds(const BoundingBox& restLocal, const glm::mat4& world,
                                                       std::span<const glm::mat4> palette)
    {
        // glm::min/max do not carry a NaN through, so the inputs are checked.
        const auto finite = [](const glm::mat4& m)
        {
            for (i32 c = 0; c < 4; ++c)
            {
                for (i32 r = 0; r < 4; ++r)
                {
                    if (!std::isfinite(m[c][r]))
                        return false;
                }
            }
            return true;
        };
        const glm::vec3 centre = restLocal.GetCenter();
        const glm::vec3 extent = restLocal.GetExtents();
        if (!finite(world) || !std::isfinite(centre.x) || !std::isfinite(centre.y) || !std::isfinite(centre.z) ||
            !std::isfinite(extent.x) || !std::isfinite(extent.y) || !std::isfinite(extent.z))
        {
            return NoBounds;
        }
        // The rest box under an affine matrix, by centre and extent (exact for
        // the box's AABB, two matrix-vector products instead of eight).
        const auto transformed = [&centre, &extent](const glm::mat4& m)
        {
            const glm::vec3 c(m * glm::vec4(centre, 1.0f));
            const glm::mat3 linear(m);
            glm::vec3 e(0.0f);
            for (i32 col = 0; col < 3; ++col)
                e += glm::abs(linear[col]) * extent[col];
            return BoundingBox(c - e, c + e);
        };
        BoundingBox bounds = transformed(world);
        const glm::vec3 origin(world[3]);
        bounds = bounds.Union(BoundingBox(origin, origin));
        for (const glm::mat4& bone : palette)
        {
            if (!finite(bone))
                return NoBounds;
            bounds = bounds.Union(transformed(world * bone));
        }
        return bounds;
    }
    // The rest box of a mesh a morph target set deforms, padded by
    // `maxDisplacement` (MorphTargetSet::GetMaxDisplacement: the object-space
    // bound on how far the set can move any vertex, weights combined) on every
    // side. The morph pass writes the deformed positions into the vertex buffer
    // without recomputing the stored box, so the cached shadow cascades'
    // restore (#2091) would miss a silhouette the morph moved out of it. Apply
    // before SkinnedPoseBounds: the morph moves the rest-pose vertices. A
    // non-finite or non-positive bound leaves the box as it is.
    [[nodiscard]] inline BoundingBox MorphPaddedBounds(const BoundingBox& restLocal, const f32 maxDisplacement)
    {
        if (!std::isfinite(maxDisplacement) || maxDisplacement <= 0.0f)
            return restLocal;
        BoundingBox padded = restLocal;
        padded.Min -= glm::vec3(maxDisplacement);
        padded.Max += glm::vec3(maxDisplacement);
        return padded;
    }
} // namespace OloEngine
