#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainSunVisibility.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // A line that has met no ground yet.
        constexpr f32 kUnlit = -1.0e9f;
        constexpr f32 kUnlitLimit = -1.0e8f;
        // A sun on the horizon still falls by something, or its shadows would never end.
        constexpr f32 kFlattestSlope = 0.002f;
    } // namespace

    glm::vec2 TerrainSunVisibility::Field::At(f32 x, f32 z) const
    {
        const f32 last = static_cast<f32>(Posts - 1);
        const f32 column = std::clamp((x / ExtentMetres + 0.5f) * last, 0.0f, last);
        const f32 row = std::clamp((z / ExtentMetres + 0.5f) * last, 0.0f, last);
        const u32 x0 = std::min(static_cast<u32>(column), Posts - 2);
        const u32 z0 = std::min(static_cast<u32>(row), Posts - 2);
        const f32 u = column - static_cast<f32>(x0);
        const f32 v = row - static_cast<f32>(z0);
        const auto at = [this](u32 px, u32 pz)
        { return Ceilings[static_cast<i32>(pz * Posts + px)]; };
        return glm::mix(glm::mix(at(x0, z0), at(x0 + 1, z0), u), glm::mix(at(x0, z0 + 1), at(x0 + 1, z0 + 1), u), v);
    }

    // Lines run exactly along the light, from the side it comes from, and carry the
    // shadow's height with them: one subtraction and one maximum for each post, however
    // long the shadow. Only reading the lines back onto the grid interpolates, so an edge
    // ten kilometres from its ridge is as sharp as one nearby. A line that enters the grid
    // starts with what `around` holds there.
    TerrainSunVisibility::Field TerrainSunVisibility::Sweep(const Ground& ground, const glm::vec2& toward, const glm::vec2& fallPerMetre,
                                                            const Field& around)
    {
        const u32 posts = ground.Posts;
        const f32 last = static_cast<f32>(posts - 1);
        const f32 cell = ground.ExtentMetres / last;

        // Step along the axis the light runs along more, so a line moves less than one
        // post sideways a step.
        const bool alongZ = std::abs(toward.x) < std::abs(toward.y);
        const f32 main = alongZ ? toward.y : toward.x;
        const f32 side = alongZ ? toward.x : toward.y;
        const f32 drift = -side / std::abs(main);
        const f32 total = drift * last;
        const i32 first = static_cast<i32>(std::floor(std::min(0.0f, -total)));
        const i32 lines = static_cast<i32>(std::ceil(last + std::max(0.0f, -total))) - first + 2;
        const glm::vec2 fall = fallPerMetre * (cell * std::sqrt(1.0f + drift * drift));

        // Heights and results by (step, place across), whichever axis that is.
        const auto index = [posts, alongZ](u32 along, u32 across)
        { return static_cast<sizet>(alongZ ? along * posts + across : across * posts + along); };

        TArray<glm::vec2> carried; // what a line brings to a post, its own ground left out
        TArray<glm::vec2> ceiling;
        carried.Init(glm::vec2(kUnlit), lines);
        ceiling.Init(glm::vec2(kUnlit), lines);

        Field out;
        out.Posts = posts;
        out.ExtentMetres = ground.ExtentMetres;
        out.Ceilings.SetNum(static_cast<i32>(posts * posts));
        for (u32 step = 0; step < posts; ++step)
        {
            const u32 along = main > 0.0f ? posts - 1 - step : step;
            const f32 moved = drift * static_cast<f32>(step);
            for (i32 line = 0; line < lines; ++line)
            {
                const f32 place = static_cast<f32>(line + first) + moved;
                if (place < 0.0f || place > last)
                {
                    carried[line] = ceiling[line] = glm::vec2(kUnlit);
                    continue;
                }
                const u32 across = std::min(static_cast<u32>(place), posts - 2);
                const f32 height = std::lerp(ground.Heights[index(along, across)], ground.Heights[index(along, across + 1)],
                                             place - static_cast<f32>(across));
                glm::vec2 brought = ceiling[line] - fall;
                if (ceiling[line].x < kUnlitLimit && around.Posts != 0)
                {
                    const f32 a = (static_cast<f32>(along) / last - 0.5f) * ground.ExtentMetres;
                    const f32 b = (place / last - 0.5f) * ground.ExtentMetres;
                    brought = alongZ ? around.At(b, a) : around.At(a, b);
                }
                carried[line] = brought;
                ceiling[line] = glm::max(brought, glm::vec2(height));
            }
            for (u32 across = 0; across < posts; ++across)
            {
                const f32 place = static_cast<f32>(across) - static_cast<f32>(first) - moved;
                const i32 line = std::clamp(static_cast<i32>(place), 0, lines - 2);
                const glm::vec2 a = carried[line];
                const glm::vec2 b = carried[line + 1];
                // At the rim one of the two neighbours may lie outside.
                const bool rim = std::min(a.x, b.x) < kUnlitLimit;
                const glm::vec2 value = rim ? glm::max(a, b) : glm::mix(a, b, std::clamp(place - static_cast<f32>(line), 0.0f, 1.0f));
                out.Ceilings[static_cast<i32>(index(along, across))] = glm::max(value, glm::vec2(kNoCeiling));
            }
        }
        return out;
    }

    TerrainSunVisibility TerrainSunVisibility::Compute(const Ground& inner, const Ground& wide, const glm::vec3& towardSun)
    {
        OLO_PROFILE_FUNCTION();

        TerrainSunVisibility result;
        const f32 length = glm::length(towardSun);
        if (!inner.IsUsable() || !std::isfinite(length) || length < 1.0e-6f)
        {
            OLO_CORE_ERROR("TerrainSunVisibility: no usable ground or no direction; the mountains cast no shade");
            return result;
        }
        const glm::vec3 sun = towardSun / length;
        const f32 level = glm::length(glm::vec2(sun.x, sun.z));
        const f32 elevation = std::atan2(sun.y, level);
        // Straight overhead: any side is as good, and nothing is hidden.
        const glm::vec2 toward = level > 1.0e-5f ? glm::vec2(sun.x, sun.z) / level : glm::vec2(1.0f, 0.0f);
        const auto slope = [](f32 angle)
        { return std::tan(std::clamp(angle, kFlattestSlope, 1.5607f)); };
        // The upper edge of the disc gives the ceiling of full shade, the lower edge that of any.
        const glm::vec2 fall{ slope(elevation + kSunRadiusRadians), slope(elevation - kSunRadiusRadians) };

        if (wide.IsUsable())
            result.m_Wide = Sweep(wide, toward, fall, {});
        result.m_Near = Sweep(inner, toward, fall, result.m_Wide);
        return result;
    }

    f32 TerrainSunVisibility::Share(const glm::vec2& ceilings, f32 height)
    {
        return glm::smoothstep(ceilings.x, std::max(ceilings.y, ceilings.x + kNarrowestEdgeMetres), height + kReceiverBiasMetres);
    }

    f32 TerrainSunVisibility::ShareAt(const glm::vec3& position) const
    {
        const auto inside = [&position](const Field& field)
        { return field.Posts != 0 && std::max(std::abs(position.x), std::abs(position.z)) <= field.ExtentMetres * 0.5f; };
        if (inside(m_Near))
            return Share(m_Near.At(position.x, position.z), position.y);
        if (inside(m_Wide))
            return Share(m_Wide.At(position.x, position.z), position.y);
        return 1.0f;
    }

    TArray<glm::vec2> TerrainSunVisibility::Resample(bool wide, u32 side) const
    {
        OLO_PROFILE_FUNCTION();

        const Field& field = wide ? m_Wide : m_Near;
        TArray<glm::vec2> out;
        if (field.Posts == 0 || side == 0)
            return out;
        out.SetNum(static_cast<i32>(side * side));
        for (u32 z = 0; z < side; ++z)
        {
            const f32 pz = ((static_cast<f32>(z) + 0.5f) / static_cast<f32>(side) - 0.5f) * field.ExtentMetres;
            for (u32 x = 0; x < side; ++x)
            {
                const f32 px = ((static_cast<f32>(x) + 0.5f) / static_cast<f32>(side) - 0.5f) * field.ExtentMetres;
                out[static_cast<i32>(z * side + x)] = field.At(px, pz);
            }
        }
        return out;
    }
} // namespace OloEngine
