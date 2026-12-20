// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"

#include <gtest/gtest.h>
#include <cmath>

namespace OloEngine::Tests
{
    // A crowd's shadow caster bound is the union of its guests' posed spheres.
    // A light view rejects the whole batch on that box before the GPU cull's
    // per-member support test runs, so the box must hold every point of the
    // transformed sphere, sheared placements included.
    TEST(CrowdShadowBounds, ShearedPlacementReachesWhereItsGeometryDoes)
    {
        // x' = x + y + z - 2, y' = 0.25 y, z' = 0.25 z. The columns are 1 and
        // ~1.03 long, but world X reaches sqrt(3) radii from the centre.
        glm::mat4 transform(1.0f);
        transform[1] = glm::vec4(1.0f, 0.25f, 0.0f, 0.0f);
        transform[2] = glm::vec4(1.0f, 0.0f, 0.25f, 0.0f);
        transform[3] = glm::vec4(-2.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec4 sphere{ 0.0f, 0.0f, 0.0f, std::sqrt(3.0f) }; // around the cube [-1, 1]^3
        const BoundingBox box = CrowdShadowMemberBounds(transform, sphere);

        // The cube's corners (1, 1, 1) and (-1, -1, -1) land at x = 1 and -5.
        const glm::vec3 high = transform * glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        const glm::vec3 low = transform * glm::vec4(-1.0f, -1.0f, -1.0f, 1.0f);
        EXPECT_NEAR(high.x, 1.0f, 1e-6f);
        EXPECT_NEAR(low.x, -5.0f, 1e-6f);
        EXPECT_GE(box.Max.x, high.x);
        EXPECT_LE(box.Min.x, low.x);

        // Exact, not merely conservative: each half-extent is the radius times
        // that row of the 3x3's length (sqrt(3), 0.25, 0.25).
        const f32 r = sphere.w;
        EXPECT_NEAR(box.Max.x, -2.0f + r * std::sqrt(3.0f), 1e-5f);
        EXPECT_NEAR(box.Min.x, -2.0f - r * std::sqrt(3.0f), 1e-5f);
        EXPECT_NEAR(box.Max.y, r * 0.25f, 1e-5f);
        EXPECT_NEAR(box.Min.y, -r * 0.25f, 1e-5f);
        EXPECT_NEAR(box.Max.z, r * 0.25f, 1e-5f);
    }

    TEST(CrowdShadowBounds, ScaledRotatedPlacementMatchesItsSphere)
    {
        // A quarter turn about Z with uniform scale 2 and an offset sphere
        // centre: the box is the radius-1 sphere's around the moved centre.
        glm::mat4 transform(0.0f);
        transform[0] = glm::vec4(0.0f, 2.0f, 0.0f, 0.0f);
        transform[1] = glm::vec4(-2.0f, 0.0f, 0.0f, 0.0f);
        transform[2] = glm::vec4(0.0f, 0.0f, 2.0f, 0.0f);
        transform[3] = glm::vec4(10.0f, 0.0f, -3.0f, 1.0f);
        const glm::vec4 sphere{ 0.0f, 1.0f, 0.0f, 0.5f };
        const BoundingBox box = CrowdShadowMemberBounds(transform, sphere);
        const glm::vec3 center(8.0f, 0.0f, -3.0f); // (0, 1, 0) -> (-2, 0, 0) + offset
        for (int axis = 0; axis < 3; ++axis)
        {
            EXPECT_NEAR(box.Min[axis], center[axis] - 1.0f, 1e-5f) << "axis " << axis;
            EXPECT_NEAR(box.Max[axis], center[axis] + 1.0f, 1e-5f) << "axis " << axis;
        }
    }
} // namespace OloEngine::Tests
