#pragma once

#include "OloEngine/Core/Base.h"

#include <limits>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine
{
    // Axis-aligned bounding box
    struct BoundingBox
    {
        glm::vec3 Min{ 0.0f };
        glm::vec3 Max{ 0.0f };

        BoundingBox() = default;

        constexpr BoundingBox(const glm::vec3& min, const glm::vec3& max)
            : Min(min), Max(max) {}

        // Create a bounding box from an array of points
        BoundingBox(const glm::vec3* points, sizet count)
        {
            if (count == 0)
            {
                Min = glm::vec3(0.0f);
                Max = glm::vec3(0.0f);
                return;
            }

            Min = points[0];
            Max = points[0];

            for (sizet i = 1; i < count; ++i)
            {
                Min = glm::min(Min, points[i]);
                Max = glm::max(Max, points[i]);
            }
        }

        // Get the center of the box
        [[nodiscard]] glm::vec3 GetCenter() const
        {
            return (Min + Max) * 0.5f;
        }

        // Get the size of the box
        [[nodiscard]] glm::vec3 GetSize() const
        {
            return Max - Min;
        }

        // Get the extents (half-size) of the box
        [[nodiscard]] glm::vec3 GetExtents() const
        {
            return GetSize() * 0.5f;
        }

        // Union (combine) this bounding box with another
        [[nodiscard]] BoundingBox Union(const BoundingBox& other) const
        {
            return BoundingBox(
                glm::min(Min, other.Min),
                glm::max(Max, other.Max));
        }

        // Transform the bounding box by a matrix
        [[nodiscard]] BoundingBox Transform(const glm::mat4& transform) const
        {
            // Get the 8 corners of the box
            glm::vec3 corners[8];
            corners[0] = glm::vec3(Min.x, Min.y, Min.z);
            corners[1] = glm::vec3(Max.x, Min.y, Min.z);
            corners[2] = glm::vec3(Min.x, Max.y, Min.z);
            corners[3] = glm::vec3(Max.x, Max.y, Min.z);
            corners[4] = glm::vec3(Min.x, Min.y, Max.z);
            corners[5] = glm::vec3(Max.x, Min.y, Max.z);
            corners[6] = glm::vec3(Min.x, Max.y, Max.z);
            corners[7] = glm::vec3(Max.x, Max.y, Max.z);

            // Transform all corners
            for (auto& corner : corners)
            {
                glm::vec4 transformedCorner = transform * glm::vec4(corner, 1.0f);
                corner = glm::vec3(transformedCorner) / transformedCorner.w;
            }

            // Create a new bounding box from the transformed corners
            return BoundingBox(corners, 8);
        }
    };

    // Sentinel value: WorldBounds.Min == FLT_MAX means "no bounds — include in every view".
    inline constexpr BoundingBox NoBounds{
        glm::vec3(std::numeric_limits<f32>::max()),
        glm::vec3(-std::numeric_limits<f32>::max())
    };

    // How long the linear part of `transform` can make a unit vector: exact for
    // translate * rotate * scale, never too short for anything else. The longest
    // column is too short once a parent's non-uniform scale is applied to a rotated
    // child: Scale(10, 1, 1) * Rotate(45 deg) has columns of about 7 and stretches
    // by 10. The bound is the largest row sum of the matrix of column products,
    // whose largest eigenvalue is the squared stretch. The exact value costs
    // trigonometry (StretchBound, FoliageShadowInvalidation.h). GLSL twin:
    // oloMaxStretch (MathCommon.glsl).
    [[nodiscard]] inline f32 MaxStretch(const glm::mat4& transform)
    {
        const glm::vec3 x(transform[0]);
        const glm::vec3 y(transform[1]);
        const glm::vec3 z(transform[2]);
        const f32 xy = glm::abs(glm::dot(x, y));
        const f32 xz = glm::abs(glm::dot(x, z));
        const f32 yz = glm::abs(glm::dot(y, z));
        return glm::sqrt(glm::max(glm::max(glm::dot(x, x) + xy + xz, glm::dot(y, y) + xy + yz),
                                  glm::dot(z, z) + xz + yz));
    }

    // Bounding sphere
    struct BoundingSphere
    {
        glm::vec3 Center;
        f32 Radius;

        BoundingSphere() = default;

        BoundingSphere(const glm::vec3& center, f32 radius)
            : Center(center), Radius(radius) {}

        // Create a bounding sphere from an array of points
        BoundingSphere(const glm::vec3* points, sizet count)
        {
            if (count == 0)
            {
                Center = glm::vec3(0.0f);
                Radius = 0.0f;
                return;
            }

            // Calculate the center as the average of all points
            Center = glm::vec3(0.0f);
            for (sizet i = 0; i < count; ++i)
            {
                Center += points[i];
            }
            Center /= static_cast<f32>(count);

            // Calculate the radius as the maximum distance from the center
            Radius = 0.0f;
            for (sizet i = 0; i < count; ++i)
            {
                f32 distance = glm::length(points[i] - Center);
                Radius = glm::max(Radius, distance);
            }
        }

        // Create a bounding sphere from a bounding box
        explicit BoundingSphere(const BoundingBox& box)
            : Center(box.GetCenter()), Radius(glm::length(box.GetExtents()))
        {
        }

        // Transform the bounding sphere by a matrix
        [[nodiscard]] BoundingSphere Transform(const glm::mat4& transform) const
        {
            // Transform the center
            glm::vec4 transformedCenter = transform * glm::vec4(Center, 1.0f);
            glm::vec3 newCenter = glm::vec3(transformedCenter) / transformedCenter.w;

            // The largest stretch, with a small safety margin
            f32 newRadius = Radius * MaxStretch(transform) * 1.05f;

            return BoundingSphere(newCenter, newRadius);
        }
    };
} // namespace OloEngine
