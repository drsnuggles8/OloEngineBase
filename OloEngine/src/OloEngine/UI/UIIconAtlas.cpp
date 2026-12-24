#include "OloEnginePCH.h"
#include "OloEngine/UI/UIIconAtlas.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <glm/glm.hpp>

namespace OloEngine::UIIconAtlas
{
    namespace
    {
        struct Glyph
        {
            std::string_view Name;
            const char* Path;
        };

        // Embedded at configure time so the cooked game has no loose SVG dependency.
        constexpr Glyph Icons[] = {
#include "InstrumentPaths.inl"
        };
        static_assert(std::size(Icons) <= Columns * Columns);

        struct Stroke
        {
            glm::vec2 Start;
            glm::vec2 Delta;
            f32 InverseLengthSquared;
        };

        TArray<Stroke> ReadStrokes(const char* path)
        {
            std::istringstream input(path);
            TArray<Stroke> strokes;
            glm::vec2 previous(0), point(0);
            char command = 0;
            while (input >> command >> point.x >> point.y)
            {
                const auto delta = point - previous;
                if (const auto lengthSquared = glm::dot(delta, delta); command == 'L' && lengthSquared > 0)
                    strokes.Add(Stroke{ previous, delta, 1.0f / lengthSquared });
                previous = point;
            }
            return strokes;
        }
    } // namespace

    int Find(std::string_view name)
    {
        for (sizet i = 0; i < std::size(Icons); ++i)
            if (Icons[i].Name == name)
                return static_cast<int>(i);
        return -1;
    }

    TArray<u32> Rasterize()
    {
        TArray<u32> pixels;
        // Tiles without an icon stay clear.
        pixels.SetNumZeroed(Width * Width);
        for (u32 i = 0; i < std::size(Icons); ++i)
        {
            const auto strokes = ReadStrokes(Icons[i].Path);
            for (u32 y = 0; y < Tile; ++y)
            {
                for (u32 x = 0; x < Tile; ++x)
                {
                    const auto p = (glm::vec2(x, y) + 0.5f) * (24.0f / Tile);
                    f32 nearest = 16.0f;
                    for (const auto& stroke : strokes)
                    {
                        const auto d = p - stroke.Start;
                        const f32 t = std::clamp(glm::dot(d, stroke.Delta) * stroke.InverseLengthSquared, 0.0f, 1.0f);
                        const auto v = d - t * stroke.Delta;
                        nearest = std::min(nearest, glm::dot(v, v));
                    }
                    // Signed distance to the union of round-capped 1.75-unit strokes.
                    const f32 coverage = std::clamp(0.5f + (0.875f - std::sqrt(nearest)) / 6.0f, 0.0f, 1.0f);
                    const auto index = (i / Columns * Tile + y) * Width + i % Columns * Tile + x;
                    pixels[index] = static_cast<u32>(coverage * 255.0f + 0.5f) * 0x01010101u;
                }
            }
        }
        return pixels;
    }
} // namespace OloEngine::UIIconAtlas
