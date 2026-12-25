#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "RenderingTestUtils.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/SkinnedPoseBounds.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <cmath>
#include <limits>
#include <random>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// BoundingBox Tests
// =============================================================================

TEST(BoundingBox, ConstructFromMinMax)
{
    BoundingBox box(glm::vec3(-1.0f), glm::vec3(1.0f));
    EXPECT_EQ(box.Min, glm::vec3(-1.0f));
    EXPECT_EQ(box.Max, glm::vec3(1.0f));
}

TEST(BoundingBox, CenterIsAverage)
{
    BoundingBox box(glm::vec3(-2.0f, 0.0f, -4.0f), glm::vec3(2.0f, 6.0f, 4.0f));
    glm::vec3 center = box.GetCenter();
    EXPECT_FLOAT_EQ(center.x, 0.0f);
    EXPECT_FLOAT_EQ(center.y, 3.0f);
    EXPECT_FLOAT_EQ(center.z, 0.0f);
    ValidateVec3(center, "center");
}

TEST(BoundingBox, SizeIsCorrect)
{
    BoundingBox box(glm::vec3(-1.0f, -2.0f, -3.0f), glm::vec3(1.0f, 2.0f, 3.0f));
    glm::vec3 size = box.GetSize();
    EXPECT_FLOAT_EQ(size.x, 2.0f);
    EXPECT_FLOAT_EQ(size.y, 4.0f);
    EXPECT_FLOAT_EQ(size.z, 6.0f);
}

TEST(BoundingBox, ExtentsAreHalfSize)
{
    BoundingBox box(glm::vec3(0.0f), glm::vec3(4.0f, 6.0f, 8.0f));
    glm::vec3 extents = box.GetExtents();
    EXPECT_FLOAT_EQ(extents.x, 2.0f);
    EXPECT_FLOAT_EQ(extents.y, 3.0f);
    EXPECT_FLOAT_EQ(extents.z, 4.0f);
}

TEST(BoundingBox, ContainsCorners)
{
    BoundingBox box(glm::vec3(-1.0f), glm::vec3(1.0f));
    // All 8 corners should be on the boundary (min <= corner <= max)
    glm::vec3 corners[8] = {
        { -1, -1, -1 }, { 1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 }, { -1, -1, 1 }, { 1, -1, 1 }, { -1, 1, 1 }, { 1, 1, 1 }
    };
    for (u32 i = 0; i < 8; ++i)
    {
        EXPECT_TRUE(glm::all(glm::greaterThanEqual(corners[i], box.Min)))
            << "Corner " << i << " is below Min";
        EXPECT_TRUE(glm::all(glm::lessThanEqual(corners[i], box.Max)))
            << "Corner " << i << " is above Max";
    }
}

TEST(BoundingBox, UnionContainsBoth)
{
    BoundingBox a(glm::vec3(-1.0f), glm::vec3(1.0f));
    BoundingBox b(glm::vec3(0.0f), glm::vec3(3.0f));
    BoundingBox merged = a.Union(b);

    EXPECT_EQ(merged.Min, glm::vec3(-1.0f));
    EXPECT_EQ(merged.Max, glm::vec3(3.0f));

    // Both original centers must be inside the merged box
    glm::vec3 centerA = a.GetCenter();
    glm::vec3 centerB = b.GetCenter();
    EXPECT_TRUE(glm::all(glm::greaterThanEqual(centerA, merged.Min)));
    EXPECT_TRUE(glm::all(glm::lessThanEqual(centerA, merged.Max)));
    EXPECT_TRUE(glm::all(glm::greaterThanEqual(centerB, merged.Min)));
    EXPECT_TRUE(glm::all(glm::lessThanEqual(centerB, merged.Max)));
}

TEST(BoundingBox, TransformPreservesContainment)
{
    BoundingBox box(glm::vec3(-1.0f), glm::vec3(1.0f));
    glm::vec3 pointInside(0.5f, -0.5f, 0.0f);

    // Apply a rotation + translation
    glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f));
    transform = glm::rotate(transform, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));

    BoundingBox transformedBox = box.Transform(transform);
    glm::vec4 transformedPoint4 = transform * glm::vec4(pointInside, 1.0f);
    glm::vec3 transformedPoint = glm::vec3(transformedPoint4) / transformedPoint4.w;

    // The transformed point should still be inside the transformed box
    // (conservative — the AABB of a rotated box is larger)
    EXPECT_TRUE(glm::all(glm::greaterThanEqual(transformedPoint, transformedBox.Min)))
        << "Transformed point below transformed box Min";
    EXPECT_TRUE(glm::all(glm::lessThanEqual(transformedPoint, transformedBox.Max)))
        << "Transformed point above transformed box Max";

    ValidateVec3(transformedBox.Min, "transformed Min");
    ValidateVec3(transformedBox.Max, "transformed Max");
}

TEST(BoundingBox, ConstructFromPoints)
{
    glm::vec3 points[] = {
        { 1.0f, 2.0f, 3.0f },
        { -5.0f, 0.0f, 10.0f },
        { 3.0f, -1.0f, -2.0f }
    };
    BoundingBox box(points, 3);

    EXPECT_FLOAT_EQ(box.Min.x, -5.0f);
    EXPECT_FLOAT_EQ(box.Min.y, -1.0f);
    EXPECT_FLOAT_EQ(box.Min.z, -2.0f);
    EXPECT_FLOAT_EQ(box.Max.x, 3.0f);
    EXPECT_FLOAT_EQ(box.Max.y, 2.0f);
    EXPECT_FLOAT_EQ(box.Max.z, 10.0f);
}

TEST(BoundingBox, DegenerateZeroSizeBox)
{
    BoundingBox box(glm::vec3(5.0f), glm::vec3(5.0f));
    glm::vec3 center = box.GetCenter();
    glm::vec3 size = box.GetSize();

    EXPECT_EQ(center, glm::vec3(5.0f));
    EXPECT_EQ(size, glm::vec3(0.0f));
    ValidateVec3(center, "degenerate center");
    ValidateVec3(size, "degenerate size");
}

TEST(BoundingBox, ConstructFromZeroPoints)
{
    BoundingBox box(nullptr, 0);
    EXPECT_EQ(box.Min, glm::vec3(0.0f));
    EXPECT_EQ(box.Max, glm::vec3(0.0f));
}

// =============================================================================
// BoundingSphere Tests
// =============================================================================

TEST(BoundingSphere, ConstructFromCenterRadius)
{
    BoundingSphere sphere(glm::vec3(1.0f, 2.0f, 3.0f), 5.0f);
    EXPECT_EQ(sphere.Center, glm::vec3(1.0f, 2.0f, 3.0f));
    EXPECT_FLOAT_EQ(sphere.Radius, 5.0f);
}

TEST(BoundingSphere, ContainsCenter)
{
    BoundingSphere sphere(glm::vec3(10.0f, 20.0f, 30.0f), 1.0f);
    glm::vec3 expectedCenter(10.0f, 20.0f, 30.0f);
    EXPECT_EQ(sphere.Center, expectedCenter)
        << "Constructor should set Center correctly";
    f32 distFromExpected = glm::length(sphere.Center - expectedCenter);
    EXPECT_LE(distFromExpected, sphere.Radius)
        << "Expected center should be contained in sphere";
}

TEST(BoundingSphere, ConstructFromBoundingBox)
{
    BoundingBox box(glm::vec3(-2.0f), glm::vec3(2.0f));
    BoundingSphere sphere(box);

    EXPECT_EQ(sphere.Center, box.GetCenter());
    EXPECT_FLOAT_EQ(sphere.Radius, glm::length(box.GetExtents()));
    ValidateVec3(sphere.Center, "sphere center from box");
}

TEST(BoundingSphere, ConstructFromPoints)
{
    glm::vec3 points[] = {
        { 0.0f, 0.0f, 0.0f },
        { 2.0f, 0.0f, 0.0f },
        { 0.0f, 2.0f, 0.0f },
        { 0.0f, 0.0f, 2.0f }
    };
    BoundingSphere sphere(points, 4);

    // Center should be the average
    glm::vec3 expectedCenter(0.5f, 0.5f, 0.5f);
    EXPECT_NEAR(sphere.Center.x, expectedCenter.x, 1e-5f);
    EXPECT_NEAR(sphere.Center.y, expectedCenter.y, 1e-5f);
    EXPECT_NEAR(sphere.Center.z, expectedCenter.z, 1e-5f);

    // Radius should be max distance from center to any point
    for (u32 i = 0; i < 4; ++i)
    {
        f32 dist = glm::length(points[i] - sphere.Center);
        EXPECT_LE(dist, sphere.Radius + 1e-5f)
            << "Point " << i << " outside constructed sphere";
    }
}

TEST(BoundingSphere, DegenerateZeroRadius)
{
    BoundingSphere sphere(glm::vec3(1.0f, 2.0f, 3.0f), 0.0f);
    EXPECT_FLOAT_EQ(sphere.Radius, 0.0f);
    ValidateVec3(sphere.Center, "zero-radius center");
}

TEST(BoundingSphere, TransformPreservesContainment)
{
    BoundingSphere sphere(glm::vec3(0.0f), 2.0f);

    // Apply uniform scale + translation
    glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f));
    transform = glm::scale(transform, glm::vec3(2.0f));

    BoundingSphere transformed = sphere.Transform(transform);

    // The transformed center should be at (10, 0, 0)
    EXPECT_NEAR(transformed.Center.x, 10.0f, 1e-4f);
    EXPECT_NEAR(transformed.Center.y, 0.0f, 1e-4f);
    EXPECT_NEAR(transformed.Center.z, 0.0f, 1e-4f);

    // Radius should be scaled (with 1.05x safety margin from the implementation)
    EXPECT_GE(transformed.Radius, 2.0f * 2.0f) << "Transformed radius should be at least scale * original";
    ValidateVec3(transformed.Center, "transformed sphere center");
}

// A parent's non-uniform scale on a rotated child shears it. The longest column of
// such a matrix is shorter than its largest stretch (#2106).
TEST(BoundingSphere, TransformHoldsTheBoxUnderAShearedTransform)
{
    const glm::mat4 one(1.0f);
    // Turns the box's diagonal to +Z, so all three columns share the stretch along Z.
    const glm::mat4 diagonalToZ = glm::rotate(one, std::acos(1.0f / std::sqrt(3.0f)), glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f)));
    const std::array transforms{
        glm::scale(one, glm::vec3(10.0f, 1.0f, 1.0f)) * glm::rotate(one, glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)),
        glm::scale(one, glm::vec3(1.0f, 1.0f, 20.0f)) * diagonalToZ,
        glm::translate(one, glm::vec3(5.0f, -3.0f, 2.0f)) * glm::scale(one, glm::vec3(0.5f, 3.0f, 8.0f)) * diagonalToZ *
            glm::scale(one, glm::vec3(2.0f, 2.0f, 1.5f)),
    };
    const BoundingBox box(glm::vec3(-0.5f), glm::vec3(0.5f));
    for (sizet i = 0; i < transforms.size(); ++i)
    {
        const BoundingSphere world = BoundingSphere(box).Transform(transforms[i]);
        for (u32 corner = 0; corner < 8; ++corner)
        {
            const glm::vec3 local((corner & 1u) ? 0.5f : -0.5f, (corner & 2u) ? 0.5f : -0.5f, (corner & 4u) ? 0.5f : -0.5f);
            const glm::vec3 placed(transforms[i] * glm::vec4(local, 1.0f));
            EXPECT_LE(glm::length(placed - world.Center), world.Radius) << "transform " << i << ", corner " << corner;
        }
    }
}

TEST(BoundingSphere, MaxStretchIsTheLargestScaleWithoutShear)
{
    const glm::mat4 one(1.0f);
    const glm::mat4 placed = glm::translate(one, glm::vec3(100.0f, 0.0f, -40.0f)) *
                             glm::rotate(one, 1.1f, glm::normalize(glm::vec3(1.0f, -2.0f, 0.5f))) *
                             glm::scale(one, glm::vec3(0.5f, 3.0f, 2.0f));
    EXPECT_NEAR(MaxStretch(placed), 3.0f, 1e-4f);
}

TEST(BoundingSphere, ConstructFromZeroPoints)
{
    BoundingSphere sphere(nullptr, 0);
    EXPECT_EQ(sphere.Center, glm::vec3(0.0f));
    EXPECT_FLOAT_EQ(sphere.Radius, 0.0f);
}

// =============================================================================
// SkinnedPoseBounds (#2091: the cached cascades restore the texels a skinned
// caster's bounds cover, so they must hold the posed mesh, not the rest pose)
// =============================================================================

TEST(SkinnedPoseBounds, HoldsEveryPosedVertexTheRestPoseBoxMisses)
{
    // A 2 m figure; bone 1 swings everything it weights 120 degrees about a
    // shoulder at (0.5, 1.5, 0), past the rest box's top and side.
    const BoundingBox rest(glm::vec3(-0.5f, 0.0f, -0.3f), glm::vec3(0.5f, 2.0f, 0.3f));
    const glm::vec3 shoulder(0.5f, 1.5f, 0.0f);
    const glm::mat4 swing = glm::translate(glm::mat4(1.0f), shoulder) *
                            glm::rotate(glm::mat4(1.0f), glm::radians(120.0f), glm::vec3(0.0f, 0.0f, 1.0f)) *
                            glm::translate(glm::mat4(1.0f), -shoulder);
    const std::array<glm::mat4, 2> palette{ glm::mat4(1.0f), swing };
    const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(40.0f, 3.0f, -7.0f)) *
                            glm::rotate(glm::mat4(1.0f), 0.6f, glm::vec3(0.0f, 1.0f, 0.0f));

    const BoundingBox posed = SkinnedPoseBounds(rest, world, palette);
    const BoundingBox restWorld = rest.Transform(world);
    const auto inside = [](const BoundingBox& box, const glm::vec3& p)
    {
        constexpr f32 kEps = 1e-4f;
        return glm::all(glm::greaterThanEqual(p, box.Min - kEps)) && glm::all(glm::lessThanEqual(p, box.Max + kEps));
    };

    std::mt19937 rng(2091u);
    std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
    u32 outsideRest = 0;
    for (u32 i = 0; i < 4096u; ++i)
    {
        const glm::vec3 v = rest.Min + glm::vec3(unit(rng), unit(rng), unit(rng)) * (rest.Max - rest.Min);
        const f32 w1 = unit(rng);
        // The shader's blend: sum_i w_i * B_i, weights summing to one.
        const glm::mat4 skin = palette[0] * (1.0f - w1) + palette[1] * w1;
        const glm::vec3 p(world * skin * glm::vec4(v, 1.0f));
        EXPECT_TRUE(inside(posed, p)) << "vertex " << i << " leaves the pose bounds";
        outsideRest += inside(restWorld, p) ? 0u : 1u;
    }
    EXPECT_GT(outsideRest, 0u) << "the pose never left the rest box: the case tests nothing";

    // The rest pose (every bone the identity) is the rest box.
    const std::array<glm::mat4, 2> restPalette{ glm::mat4(1.0f), glm::mat4(1.0f) };
    const BoundingBox still = SkinnedPoseBounds(rest, glm::mat4(1.0f), restPalette);
    EXPECT_NEAR(glm::length(still.Min - rest.Min), 0.0f, 1e-5f);
    EXPECT_NEAR(glm::length(still.Max - rest.Max), 0.0f, 1e-5f);

    // A non-finite bone is no bounds (every view), never a NaN box.
    std::array<glm::mat4, 2> broken = palette;
    broken[1][3][1] = std::numeric_limits<f32>::quiet_NaN();
    const BoundingBox none = SkinnedPoseBounds(rest, world, broken);
    EXPECT_GE(none.Min.x, std::numeric_limits<f32>::max());
}

// A morph target set moves the rest-pose vertices by at most its
// GetMaxDisplacement (weights in [0, 1], combining additively); the morph pass
// writes them into the vertex buffer and leaves the stored box alone. The
// padded box, posed, must hold every morphed-then-skinned vertex.
TEST(SkinnedPoseBounds, AMorphPaddedRestBoxHoldsEveryMorphedVertex)
{
    const BoundingBox rest(glm::vec3(-0.5f, 0.0f, -0.3f), glm::vec3(0.5f, 2.0f, 0.3f));
    // Two targets: the face pushed 0.4 m forward, the jaw 0.25 m down.
    const glm::vec3 forward(0.0f, 0.0f, 0.4f);
    const glm::vec3 down(0.0f, -0.25f, 0.0f);
    const f32 maxDisplacement = glm::length(forward) + glm::length(down);
    const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(12.0f, 0.0f, 5.0f)) *
                            glm::rotate(glm::mat4(1.0f), 1.1f, glm::vec3(0.0f, 1.0f, 0.0f));
    const std::array<glm::mat4, 1> palette{ glm::mat4(1.0f) };

    const BoundingBox padded = SkinnedPoseBounds(MorphPaddedBounds(rest, maxDisplacement), world, palette);
    const BoundingBox unpadded = SkinnedPoseBounds(rest, world, palette);
    const auto inside = [](const BoundingBox& box, const glm::vec3& p)
    {
        constexpr f32 kEps = 1e-4f;
        return glm::all(glm::greaterThanEqual(p, box.Min - kEps)) && glm::all(glm::lessThanEqual(p, box.Max + kEps));
    };
    std::mt19937 rng(20912u);
    std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
    u32 outsideRest = 0;
    for (u32 i = 0; i < 4096u; ++i)
    {
        const glm::vec3 v = rest.Min + glm::vec3(unit(rng), unit(rng), unit(rng)) * (rest.Max - rest.Min);
        const glm::vec3 morphed = v + unit(rng) * forward + unit(rng) * down;
        const glm::vec3 p(world * glm::vec4(morphed, 1.0f));
        EXPECT_TRUE(inside(padded, p)) << "morphed vertex " << i << " leaves the padded bounds";
        outsideRest += inside(unpadded, p) ? 0u : 1u;
    }
    EXPECT_GT(outsideRest, 0u) << "no morph left the rest box: the case tests nothing";

    // No bound, a zero bound or a non-finite one leaves the box as it is.
    for (const f32 none : { 0.0f, -1.0f, std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity() })
    {
        const BoundingBox same = MorphPaddedBounds(rest, none);
        for (i32 axis = 0; axis < 3; ++axis)
        {
            EXPECT_FLOAT_EQ(same.Min[axis], rest.Min[axis]);
            EXPECT_FLOAT_EQ(same.Max[axis], rest.Max[axis]);
        }
    }
}
