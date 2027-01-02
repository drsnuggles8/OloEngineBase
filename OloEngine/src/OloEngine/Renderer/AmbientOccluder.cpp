#include "OloEnginePCH.h"
#include "OloEngine/Renderer/AmbientOccluder.h"

#include <utility>

namespace OloEngine::AmbientOccluders
{
    void Pack(std::span<const AmbientOccluder> boxes, const glm::vec3& eye, const glm::mat4& viewRelative,
              const glm::mat4& projection, const glm::vec3& renderOrigin, u32 limit, std::vector<Packed>& out)
    {
        OLO_PROFILE_FUNCTION();

        out.clear();
        const auto finite = [](const glm::vec3& v)
        { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };

        // Whether anything within `reach` of a place in view space can be in the picture.
        const bool perspective = std::abs(projection[2][3]) > 0.5f;
        // The four sides of what is drawn: a tile of a large picture looks past the middle.
        const glm::mat4 rows = glm::transpose(projection);
        const std::array<glm::vec4, 4> sides{ rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1] };
        const auto inPicture = [&](const glm::vec3& at, f32 reach)
        {
            return !perspective || (-at.z > -reach && std::ranges::all_of(sides, [&](const glm::vec4& side)
                                                                          { return glm::dot(side, glm::vec4(at, 1.0f)) > -reach * glm::length(glm::vec3(side)); }));
        };

        // By how large each is in the picture.
        struct Seen
        {
            f32 Order; // its size, and for a named one a little less
            f32 Size;
            u32 Index;
        };
        std::vector<Seen> sizes;
        sizes.reserve(boxes.size());
        for (u32 i = 0; i < static_cast<u32>(boxes.size()); ++i)
        {
            const auto& box = boxes[i];
            if (!finite(box.Center) || !finite(box.HalfExtents) || !std::isfinite(box.Density) || !std::isfinite(box.AxisX.x) ||
                !std::isfinite(box.AxisX.y))
                continue;
            if (box.Density <= 0.0f || std::min({ box.HalfExtents.x, box.HalfExtents.y, box.HalfExtents.z }) < kThinnest ||
                glm::dot(box.AxisX, box.AxisX) < 1e-6f)
                continue;
            const f32 radius = glm::length(box.HalfExtents);
            const f32 size = radius / std::max(glm::length(box.Center - eye), 1.0f);
            if (size > 0.5f * kSmallestSize && std::isfinite(size) &&
                inPicture(glm::vec3(viewRelative * glm::vec4(box.Center - renderOrigin, 1.0f)), radius + 2.0f * box.HalfExtents.y * kReachPerHeight))
            {
                // Keys that follow each other are spread evenly by the golden ratio.
                const f32 share = static_cast<f32>(box.Key * 2654435769u) / 4294967296.0f;
                sizes.push_back({ size * std::exp2(-kKeySpread * share), size, i });
            }
        }
        // The largest first; of two alike the earlier, so that a tie has an answer.
        const auto kept = sizes.begin() + static_cast<std::ptrdiff_t>(std::min<sizet>(sizes.size(), limit));
        std::partial_sort(sizes.begin(), kept, sizes.end(), [](const auto& a, const auto& b)
                          { return a.Order > b.Order || (a.Order >= b.Order && a.Index < b.Index); });
        sizes.erase(kept, sizes.end());
        // By place and not by size: in a crowd of people alike, a fade by size takes all of them at once.
        const u32 fading = std::clamp(limit / 4u, 1u, kFadingBoxes);
        for (sizet place = 0; place < sizes.size(); ++place)
        {
            auto& shown = sizes[place].Size;
            shown = glm::smoothstep(0.5f * kSmallestSize, kSmallestSize, shown) *
                    std::min(static_cast<f32>(limit - place) / static_cast<f32>(fading), 1.0f);
        }
        // A fixed order: the shade is a product, and the same picture must come out the same.
        std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b)
                  { return a.Index < b.Index; });

        const glm::mat3 turn(viewRelative);
        for (const auto& [order, shown, index] : sizes)
        {
            const auto& box = boxes[index];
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
