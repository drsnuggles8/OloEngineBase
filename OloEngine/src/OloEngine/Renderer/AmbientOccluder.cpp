#include "OloEnginePCH.h"
#include "OloEngine/Renderer/AmbientOccluder.h"

#include <utility>

namespace OloEngine::AmbientOccluders
{
    void Pack(std::span<const AmbientOccluder> boxes, const glm::vec3& eye, const glm::mat4& viewRelative,
              const glm::vec3& renderOrigin, u32 limit, std::vector<Packed>& out)
    {
        OLO_PROFILE_FUNCTION();

        out.clear();
        const auto finite = [](const glm::vec3& v)
        { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };

        // By how large each is in the picture.
        std::vector<std::pair<f32, u32>> sizes;
        sizes.reserve(boxes.size());
        for (u32 i = 0; i < static_cast<u32>(boxes.size()); ++i)
        {
            const auto& box = boxes[i];
            if (!finite(box.Center) || !finite(box.HalfExtents) || !std::isfinite(box.Density) || !std::isfinite(box.AxisX.x) ||
                !std::isfinite(box.AxisX.y))
                continue;
            if (box.Density <= 0.0f || std::min({ box.HalfExtents.x, box.HalfExtents.y, box.HalfExtents.z }) <= 0.0f ||
                glm::dot(box.AxisX, box.AxisX) < 1e-6f)
                continue;
            const f32 size = glm::length(box.HalfExtents) / std::max(glm::length(box.Center - eye), 1.0f);
            if (size > 0.5f * kSmallestSize)
                sizes.emplace_back(size, i);
        }
        f32 smallest = 0.5f * kSmallestSize;
        if (sizes.size() > limit)
        {
            const auto first = sizes.begin() + static_cast<std::ptrdiff_t>(limit);
            std::nth_element(sizes.begin(), first, sizes.end(), [](const auto& a, const auto& b)
                             { return a.first > b.first; });
            smallest = std::max(smallest, first->first);
            sizes.resize(limit);
        }
        // A fixed order: the shade is a product, and the same picture must come out the same.
        std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b)
                  { return a.second < b.second; });

        const glm::mat3 turn(viewRelative);
        for (const auto& [size, index] : sizes)
        {
            const auto& box = boxes[index];
            const f32 shown = glm::smoothstep(smallest, std::max(2.0f * smallest, kSmallestSize), size);
            if (shown <= 0.0f)
                continue;
            const glm::vec2 x = glm::normalize(box.AxisX);
            Packed packed;
            packed.CenterDensity = glm::vec4(glm::vec3(viewRelative * glm::vec4(box.Center - renderOrigin, 1.0f)), std::min(box.Density, 1.0f) * shown);
            packed.AxisXHeight = glm::vec4(turn * glm::vec3(x.x, 0.0f, x.y) * box.HalfExtents.y, box.HalfExtents.x);
            packed.AxisZ = glm::vec4(turn * glm::vec3(-x.y, 0.0f, x.x), box.HalfExtents.z);
            out.push_back(packed);
        }
    }
} // namespace OloEngine::AmbientOccluders
