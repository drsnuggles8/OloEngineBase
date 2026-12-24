#pragma once

#include "OloEngine/Core/Base.h"
#include <glm/glm.hpp>
#include <array>
#include <utility>

namespace OloEngine
{
    // Forward declarations
    struct BoundingBox;
    struct BoundingSphere;

    // Represents a plane in 3D space using the equation: Ax + By + Cz + D = 0
    struct Plane
    {
        glm::vec3 Normal; // (A, B, C) components - normalized
        f32 Distance;     // D component

        Plane() = default;
        Plane(const glm::vec3& normal, f32 distance)
            : Normal(normal), Distance(distance) {}

        // Create a plane from three points
        Plane(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
        {
            Normal = glm::normalize(glm::cross(b - a, c - a));
            Distance = -glm::dot(Normal, a);
        }

        // Create a plane from normal and point
        Plane(const glm::vec3& normal, const glm::vec3& point)
            : Normal(glm::normalize(normal))
        {
            Distance = -glm::dot(Normal, point);
        }

        // Get signed distance from point to plane
        f32 GetSignedDistance(const glm::vec3& point) const
        {
            return glm::dot(Normal, point) + Distance;
        }
    };

    // Represents a view frustum with 6 planes
    class Frustum
    {
      public:
        enum class Planes
        {
            Near = 0,
            Far,
            Left,
            Right,
            Top,
            Bottom,
            Count
        };

        Frustum() = default;

        explicit Frustum(const glm::mat4& viewProjection);
        void Update(const glm::mat4& viewProjection);

        [[nodiscard]] bool IsPointVisible(const glm::vec3& point) const;
        [[nodiscard]] bool IsSphereVisible(const glm::vec3& center, f32 radius) const;
        [[nodiscard]] bool IsBoundingSphereVisible(const BoundingSphere& sphere) const;
        [[nodiscard]] bool IsBoxVisible(const glm::vec3& min, const glm::vec3& max) const;
        [[nodiscard]] bool IsBoundingBoxVisible(const BoundingBox& box) const;
        // Visible, or hidden only by the near plane. For an orthographic light view:
        // the box can cast a shadow into it from any distance toward the light.
        [[nodiscard]] bool IsBoxVisibleFromAnyDistance(const glm::vec3& min, const glm::vec3& max) const;

        // Moves every plane out by `metres`, for geometry that can leave its bounds that far.
        void Expand(f32 metres)
        {
            for (Plane& plane : m_Planes)
                plane.Distance += metres;
        }

        [[nodiscard]] const Plane& GetPlane(Planes plane) const
        {
            return m_Planes[static_cast<sizet>(std::to_underlying(plane))];
        }

      private:
        [[nodiscard]] static bool IsBoxInFrontOf(const Plane& plane, const glm::vec3& min, const glm::vec3& max);

        std::array<Plane, static_cast<sizet>(std::to_underlying(Planes::Count))> m_Planes;
    };
} // namespace OloEngine
