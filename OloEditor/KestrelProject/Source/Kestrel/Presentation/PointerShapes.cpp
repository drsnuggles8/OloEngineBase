#include "OloEnginePCH.h"

#include "Kestrel/Presentation/PointerShapes.h"

#include "OloEngine/Containers/Array.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace Kestrel::Pointers
{
    using namespace OloEngine;

    namespace
    {
        // All lengths are pixels at 100 % scaling, from the picture's top left.

        // A filled outline, or a line of a width with round ends.
        struct Figure
        {
            static constexpr u32 Capacity = 24;
            std::array<glm::vec2, Capacity> Points{};
            u32 Count = 0;
            bool Filled = true;
            f32 Grow = 0.0f; // rounds the corners of a filled outline; half the width of a line

            void Add(const glm::vec2 point)
            {
                OLO_CORE_ASSERT(Count < Capacity);
                Points[Count++] = point;
            }
        };

        // Figures drawn as one, with an edge round their union.
        struct Layer
        {
            static constexpr u32 Capacity = 5;
            std::array<Figure, Capacity> Figures{};
            u32 Count = 0;
            glm::vec4 Fill{ 1.0f };
            glm::vec4 Edge{ 1.0f };
            f32 EdgeWidth = 0.0f;

            void Add(const Figure& figure)
            {
                OLO_CORE_ASSERT(Count < Capacity);
                Figures[Count++] = figure;
            }
        };

        [[nodiscard]] f32 DistanceToSegment(const glm::vec2 p, const glm::vec2 a, const glm::vec2 b)
        {
            const glm::vec2 along = b - a;
            const f32 length = glm::dot(along, along);
            const f32 t = length > 1e-9f ? std::clamp(glm::dot(p - a, along) / length, 0.0f, 1.0f) : 0.0f;
            return glm::length(p - a - along * t);
        }

        // Negative inside.
        [[nodiscard]] f32 SignedDistance(const Figure& figure, const glm::vec2 p)
        {
            const u32 count = figure.Count;
            if (count == 1)
                return glm::length(p - figure.Points[0]) - figure.Grow;
            f32 nearest = std::numeric_limits<f32>::max();
            bool inside = false;
            const u32 segments = figure.Filled ? count : count - 1;
            for (u32 i = 0; i < segments; ++i)
            {
                const glm::vec2 a = figure.Points[i];
                const glm::vec2 b = figure.Points[(i + 1) % count];
                nearest = std::min(nearest, DistanceToSegment(p, a, b));
                if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
                    inside = !inside;
            }
            return (figure.Filled && inside ? -nearest : nearest) - figure.Grow;
        }

        [[nodiscard]] Figure Outline(std::initializer_list<glm::vec2> points, const f32 rounding = 0.0f)
        {
            Figure figure;
            for (const auto& point : points)
                figure.Add(point);
            figure.Grow = rounding;
            return figure;
        }

        [[nodiscard]] Figure Line(std::initializer_list<glm::vec2> points, const f32 width)
        {
            Figure figure = Outline(points, width * 0.5f);
            figure.Filled = false;
            return figure;
        }

        [[nodiscard]] Figure Disc(const glm::vec2 centre, const f32 radius)
        {
            return Outline({ centre }, radius);
        }

        [[nodiscard]] glm::vec2 OnCircle(const glm::vec2 centre, const f32 radius, const f32 angle)
        {
            return centre + radius * glm::vec2(std::cos(angle), std::sin(angle));
        }

        // One layer over the earlier ones. The themes' glass panels are translucent; a pointer is not.
        void Add(TArray<Layer>& layers, const glm::vec4& fill, const glm::vec4& edge, const f32 edgeWidth,
                 std::initializer_list<Figure> figures)
        {
            Layer layer;
            for (const auto& figure : figures)
                layer.Add(figure);
            layer.Fill = glm::vec4(glm::vec3(fill), 1.0f);
            layer.Edge = glm::vec4(glm::vec3(edge), 1.0f);
            layer.EdgeWidth = edgeWidth;
            layers.Add(layer);
        }

        // What a theme's pointers are made of: the body and its edge, a sign and the ink on it. One
        // of body and edge is always light and the other dark, so a pointer shows on snow and on
        // a dark panel.
        struct Dress
        {
            glm::vec4 Body;
            glm::vec4 Edge;
            glm::vec4 Sign;
            glm::vec4 Ink;
            f32 EdgeWidth;
            f32 Rounding;
        };

        [[nodiscard]] Dress DressOf(const Menu::Theme& theme)
        {
            switch (theme.Style)
            {
                case Menu::Form::Signs:
                    return { theme.Accent, theme.TextInverse, theme.StateTest, theme.Text, 1.6f, 0.15f };
                case Menu::Form::Boards:
                    return { theme.Accent, theme.TextInverse, theme.AccentHover, theme.TextInverse, 1.6f, 0.6f };
                case Menu::Form::Notebook:
                    return { theme.Text, theme.SurfaceRaised, theme.Hover, theme.Text, 1.5f, 0.4f };
                case Menu::Form::Instrument:
                    break;
            }
            return { theme.Surface, theme.Text, theme.Accent, theme.TextInverse, 1.5f, 0.7f };
        }

        // The arrow each theme points with: a dart, a signpost's arrow, a brass handle, a pencil. The
        // tip is at the top left in all of them.
        void AddArrow(TArray<Layer>& layers, const Menu::Theme& theme, const Dress& dress)
        {
            switch (theme.Style)
            {
                case Menu::Form::Signs:
                    Add(layers, dress.Body, dress.Edge, dress.EdgeWidth,
                        { Outline({ { 1.5f, 1.5f }, { 1.5f, 15.0f }, { 5.4f, 11.6f }, { 10.6f, 19.6f }, { 14.2f, 17.2f }, { 9.1f, 9.4f }, { 14.2f, 8.0f } },
                                  dress.Rounding) });
                    return;
                case Menu::Form::Boards:
                    Add(layers, dress.Body, dress.Edge, dress.EdgeWidth,
                        { Outline({ { 2.2f, 2.2f }, { 6.2f, 17.6f }, { 9.6f, 11.2f }, { 16.6f, 8.6f } }, dress.Rounding),
                          Line({ { 9.0f, 9.4f }, { 15.4f, 16.4f } }, 3.0f), Disc({ 15.8f, 16.8f }, 2.5f) });
                    return;
                case Menu::Form::Notebook:
                {
                    // Along the pencil and across it.
                    const auto at = [](const f32 along, const f32 across)
                    {
                        constexpr f32 d = glm::one_over_root_two<f32>();
                        return glm::vec2(1.5f + (along - across) * d, 1.5f + (along + across) * d);
                    };
                    constexpr f32 half = 2.9f;
                    const Figure pencil = Outline({ at(0.0f, 0.0f), at(6.5f, half), at(20.0f, half), at(20.0f, -half), at(6.5f, -half) }, 0.3f);
                    constexpr glm::vec4 yellow{ 0.941f, 0.761f, 0.227f, 1.0f };
                    constexpr glm::vec4 wood{ 0.965f, 0.890f, 0.745f, 1.0f };
                    // Paper, ink and paint from the outside in.
                    Add(layers, dress.Body, dress.Edge, 2.3f, { pencil });
                    Add(layers, yellow, dress.Body, 1.2f, { pencil });
                    Add(layers, wood, wood, 0.0f, { Outline({ at(0.0f, 0.0f), at(6.5f, half), at(6.5f, -half) }, 0.2f) });
                    Add(layers, dress.Body, dress.Body, 0.0f, { Outline({ at(0.0f, 0.0f), at(2.6f, 1.2f), at(2.6f, -1.2f) }, 0.3f) });
                    Add(layers, theme.StateClosed, theme.StateClosed, 0.0f,
                        { Outline({ at(17.4f, half), at(20.0f, half), at(20.0f, -half), at(17.4f, -half) }, 0.2f) });
                    return;
                }
                case Menu::Form::Instrument:
                    break;
            }
            Add(layers, dress.Body, dress.Edge, dress.EdgeWidth,
                { Outline({ { 2.2f, 2.2f }, { 6.6f, 19.0f }, { 10.2f, 11.4f }, { 18.0f, 8.2f } }, dress.Rounding) });
        }

        [[nodiscard]] TArray<Layer> LayersOf(const Menu::Theme& theme, const Shape shape)
        {
            const Dress dress = DressOf(theme);
            constexpr glm::vec4 white{ 1.0f };
            constexpr glm::vec2 sign{ 22.6f, 22.6f };
            constexpr glm::vec2 middle{ static_cast<f32>(kSize) * 0.5f };
            TArray<Layer> layers;
            switch (shape)
            {
                case Shape::Select:
                    AddArrow(layers, theme, dress);
                    break;
                case Shape::Build:
                    // A disc with a plus.
                    AddArrow(layers, theme, dress);
                    Add(layers, dress.Sign, dress.Ink, 1.3f, { Disc(sign, 6.6f) });
                    Add(layers, dress.Ink, dress.Ink, 0.0f,
                        { Line({ sign - glm::vec2(3.6f, 0.0f), sign + glm::vec2(3.6f, 0.0f) }, 2.1f),
                          Line({ sign - glm::vec2(0.0f, 3.6f), sign + glm::vec2(0.0f, 3.6f) }, 2.1f) });
                    break;
                case Shape::NotAllowed:
                {
                    // Eight corners with a bar: another outline than the disc, not only another colour.
                    AddArrow(layers, theme, dress);
                    Figure octagon;
                    for (i32 i = 0; i < 8; ++i)
                        octagon.Add(OnCircle(sign, 6.9f, glm::pi<f32>() * (0.125f + 0.25f * static_cast<f32>(i))));
                    octagon.Grow = 0.2f;
                    Add(layers, theme.StateClosed, white, 1.4f, { octagon });
                    Add(layers, white, white, 0.0f, { Line({ sign - glm::vec2(3.5f, 0.0f), sign + glm::vec2(3.5f, 0.0f) }, 2.6f) });
                    break;
                }
                case Shape::Drag:
                {
                    // Four arrows from the middle.
                    constexpr f32 stem = 1.5f;
                    constexpr f32 head = 4.6f;
                    constexpr f32 reach = 12.4f;
                    // One arrow, along it and across it.
                    constexpr std::array<glm::vec2, 6> arrow{ { { stem, -stem }, { reach - head, -stem }, { reach - head, -head }, { reach, 0.0f }, { reach - head, head }, { reach - head, stem } } };
                    Figure arrows;
                    for (i32 i = 0; i < 4; ++i)
                    {
                        const f32 angle = glm::half_pi<f32>() * static_cast<f32>(i);
                        const glm::vec2 out{ std::cos(angle), std::sin(angle) };
                        const glm::vec2 side{ -out.y, out.x };
                        for (const auto& point : arrow)
                            arrows.Add(middle + out * point.x + side * point.y);
                    }
                    arrows.Grow = dress.Rounding * 0.6f;
                    Add(layers, dress.Body, dress.Edge, dress.EdgeWidth, { arrows });
                    break;
                }
                case Shape::Turn:
                {
                    // Two arrows round a dot.
                    constexpr f32 radius = 8.6f;
                    constexpr i32 steps = 14;
                    std::array<Figure, 4> arrows{};
                    for (u32 i = 0; i < 2; ++i)
                    {
                        const f32 from = glm::radians(20.0f) + glm::pi<f32>() * static_cast<f32>(i);
                        const f32 to = from + glm::radians(118.0f);
                        Figure& arc = arrows[i * 2];
                        arc.Filled = false;
                        arc.Grow = 1.45f;
                        for (i32 step = 0; step <= steps; ++step)
                            arc.Add(OnCircle(middle, radius, glm::mix(from, to, static_cast<f32>(step) / static_cast<f32>(steps))));
                        const glm::vec2 end = arc.Points[arc.Count - 1];
                        const glm::vec2 across{ std::cos(to), std::sin(to) };
                        const glm::vec2 ahead{ -across.y, across.x };
                        arrows[i * 2 + 1] = Outline({ end + ahead * 5.2f, end + across * 4.4f - ahead * 0.6f, end - across * 4.4f - ahead * 0.6f },
                                                    dress.Rounding * 0.5f);
                    }
                    Add(layers, dress.Body, dress.Edge, dress.EdgeWidth, { arrows[0], arrows[1], arrows[2], arrows[3], Disc(middle, 2.3f) });
                    break;
                }
            }
            return layers;
        }

        // `colour` over what is there, for the share `cover` of the pixel. Alpha is not multiplied in.
        void Over(glm::vec4& pixel, const glm::vec4& colour, const f32 cover)
        {
            if (cover <= 0.0f)
                return;
            const f32 rest = pixel.a * (1.0f - cover);
            const f32 alpha = cover + rest;
            pixel = glm::vec4((glm::vec3(colour) * cover + glm::vec3(pixel) * rest) / alpha, alpha);
        }

        // The theme whose pointers the engine has, by its address in Menu::Themes().
        const Menu::Theme* s_Theme = nullptr;
    } // namespace

    PointerPicture Paint(const Menu::Theme& theme, const Shape shape, const f32 scale)
    {
        PointerPicture picture;
        picture.Width = picture.Height = static_cast<u32>(std::lround(static_cast<f32>(kSize) * scale));
        const bool centred = shape == Shape::Drag || shape == Shape::Turn;
        // The arrows' tips lie a pixel and a half in, where the edge round them ends.
        picture.HotSpot = glm::ivec2(static_cast<i32>((centred ? static_cast<f32>(kSize) * 0.5f : 1.5f) * scale));
        picture.Pixels.Reserve(static_cast<i32>(picture.Width * picture.Height * 4u));

        const auto layers = LayersOf(theme, shape);
        for (u32 y = 0; y < picture.Height; ++y)
        {
            for (u32 x = 0; x < picture.Width; ++x)
            {
                const glm::vec2 p = (glm::vec2(x, y) + 0.5f) / scale;
                glm::vec4 pixel{ 0.0f };
                for (const auto& layer : layers)
                {
                    f32 distance = std::numeric_limits<f32>::max();
                    for (u32 i = 0; i < layer.Count; ++i)
                        distance = std::min(distance, SignedDistance(layer.Figures[i], p));
                    if (layer.EdgeWidth > 0.0f)
                        Over(pixel, layer.Edge, std::clamp(0.5f - (distance - layer.EdgeWidth) * scale, 0.0f, 1.0f));
                    Over(pixel, layer.Fill, std::clamp(0.5f - distance * scale, 0.0f, 1.0f));
                }
                for (glm::length_t channel = 0; channel < 4; ++channel)
                    picture.Pixels.Add(static_cast<u8>(std::lround(std::clamp(pixel[channel], 0.0f, 1.0f) * 255.0f)));
            }
        }
        return picture;
    }

    void Follow(const Menu::Theme& theme)
    {
        if (s_Theme == &theme && GamePointer::HasPictures())
            return;
        s_Theme = &theme;
        GamePointer::SetPictures(kShapes, [&theme](const u32 shape, const f32 scale)
                                 { return Paint(theme, static_cast<Shape>(shape), scale); });
    }

    void Clear()
    {
        s_Theme = nullptr;
        GamePointer::Clear();
    }
} // namespace Kestrel::Pointers
