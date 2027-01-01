#include "OloEnginePCH.h"
#include "OloEngine/Precipitation/PrecipitationView.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // Without it a particle at the very edge would hover there.
        constexpr f32 kEdgeMargin = glm::radians(8.0f);
        constexpr f32 kWidestEdge = glm::radians(80.0f);
        // Metres a second the camera moves past the particles at most.
        constexpr f32 kPassing = 3.0f;

        [[nodiscard]] f32 EdgeTangent(const f32 tanHalfFov)
        {
            return tanHalfFov > 0.0f ? std::tan(std::min(std::atan(tanHalfFov) + kEdgeMargin, kWidestEdge)) : 0.0f;
        }

        [[nodiscard]] glm::quat Orientation(const PrecipitationView& view)
        {
            return glm::normalize(glm::quat_cast(glm::mat3(view.Right, view.Up, -view.Forward)));
        }
    } // namespace

    PrecipitationView PrecipitationView::FromMatrices(const glm::vec3& position, const glm::mat4& view, const glm::mat4& projection)
    {
        PrecipitationView seen;
        seen.Position = position;
        const glm::mat3 axes = glm::transpose(glm::mat3(view));
        seen.Right = axes[0];
        seen.Up = axes[1];
        seen.Forward = -axes[2];
        const bool perspective = std::abs(projection[3][3]) < 0.5f;
        const f32 scale = std::abs(projection[1][1]);
        seen.TanHalfFov = perspective && scale > 1e-4f ? 1.0f / scale : 0.0f;
        return seen;
    }

    glm::vec3 PrecipitationView::LowerEdge() const
    {
        return Up + EdgeTangent(TanHalfFov) * Forward;
    }

    glm::vec3 PrecipitationView::UpperEdge() const
    {
        return Up - EdgeTangent(TanHalfFov) * Forward;
    }

    glm::vec3 KeepFallingOnScreen(const glm::vec3& velocity, const glm::vec3& lowerEdge, const glm::vec3& upperEdge)
    {
        glm::vec3 kept = velocity;
        for (const glm::vec3& edge : { lowerEdge, upperEdge })
        {
            const glm::vec3 level(edge.x, 0.0f, edge.z);
            const f32 rises = glm::dot(kept, edge);
            if (const f32 length2 = glm::dot(level, level); rises > 0.0f && length2 > 1e-4f)
                kept -= level * (rises / length2);
        }
        return kept;
    }

    PrecipitationCarry CarryWithCamera(const PrecipitationView& before, const PrecipitationView& now, const f32 seconds)
    {
        // The camera's way past the particles: what does not lead up the screen, and no faster than kPassing.
        glm::vec3 passing = now.Position - before.Position;
        for (const glm::vec3& edge : { now.LowerEdge(), now.UpperEdge() })
        {
            if (const f32 down = glm::dot(passing, edge); down < 0.0f)
                passing -= edge * (down / glm::dot(edge, edge));
        }
        const f32 most = kPassing * std::max(seconds, 0.0f);
        if (const f32 length = glm::length(passing); length > most)
            passing *= most / length;

        PrecipitationCarry carry;
        carry.From = before.Position;
        carry.To = now.Position - passing;

        // Of the camera's turn, the part round its own up axis sweeps the view sideways: that stays.
        const glm::quat from = Orientation(before);
        const glm::quat to = Orientation(now);
        const glm::quat turned = glm::conjugate(from) * to;
        glm::quat sideways(turned.w, 0.0f, turned.y, 0.0f);
        const f32 length = std::sqrt(sideways.w * sideways.w + sideways.y * sideways.y);
        sideways = length > 1e-4f ? sideways / length : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        carry.Turn = glm::normalize(to * glm::conjugate(sideways) * glm::conjugate(from));
        return carry;
    }
} // namespace OloEngine
