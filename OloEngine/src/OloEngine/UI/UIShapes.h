#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/Texture.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    enum class UIOutline : u8;
    struct UIPanelComponent;
    struct UIButtonComponent;
    struct UIProgressBarComponent;

    struct UIShape
    {
        glm::vec4 Fill{ 1.0f };
        glm::vec4 End{ 1.0f };
        glm::vec4 Radii{ 0.0f }; // clockwise from top left
        glm::vec4 Border{ 0.0f };
        glm::vec4 Shadow{ 0.0f };
        glm::vec2 Offset{ 0.0f };
        f32 Width = 0;
        f32 Blur = 0;
        f32 Dash = 0;
        bool Pill = false;
        int Icon = -1;
        // The part of an icon that is drawn, as shares of its width (from, to) and height (from, to):
        // for a figure that is only partly filled.
        glm::vec4 IconSpan{ 0.0f, 1.0f, 0.0f, 1.0f };

        UIOutline Outline{};
        f32 Size = 0;
        glm::vec2 Angles{ 0.0f };
        glm::vec4 Line{ 0.0f };
        f32 LineWidth = 0;
        f32 LineInset = 0;
        f32 Sheen = 0;
        f32 Depth = 0;
        f32 Hatch = 0;
        bool Radial = false;
        // Repeated every Tile pixels inside the outline; none draws the plain fill.
        Ref<Texture2D> Material;
        f32 Tile = 0;
    };

    // Packed stream shared by OpenGL attributes and Vulkan's binding 57.
    struct UIShapeVertex
    {
        glm::vec4 PositionLocal;
        glm::vec4 SizeWidthDash;
        glm::vec4 Radii;
        glm::vec4 Fill;
        glm::vec4 End;
        glm::vec4 Border;
        glm::vec4 Shadow;
        glm::vec4 OffsetBlurIcon;
        glm::vec4 Outline;   // kind, size, angle, sweep
        glm::vec4 Material;  // tile, hatch pitch, sheen, radial
        glm::vec4 LineDepth; // line inset, line width, depth, material is sRGB
        glm::vec4 Line;
        i32 EntityID;
    };
    static_assert(sizeof(UIShapeVertex) == 49 * sizeof(u32));

    class UIShapeBatch
    {
      public:
        static constexpr u32 Capacity = 4096;
        [[nodiscard]] bool Full() const
        {
            return Count() >= Capacity;
        }
        [[nodiscard]] u32 Count() const
        {
            return static_cast<u32>(m_Vertices.Num()) / 4;
        }
        [[nodiscard]] UIShapeVertex* Data()
        {
            return m_Vertices.GetData();
        }
        void Clear();
        void Reset();
        void Append(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID);
        // One batch draws with one material; a shape with another one starts the next batch.
        [[nodiscard]] bool Takes(const UIShape& shape) const;
        [[nodiscard]] const Ref<Texture2D>& Material() const
        {
            return m_Material;
        }

      private:
        Ref<Texture2D> m_Material;
        TArray<UIShapeVertex> m_Vertices;
    };

    namespace UIShapes
    {
        UIShape Resolve(const UIPanelComponent& panel, f32 scale);
        UIShape Resolve(const UIButtonComponent& button, f32 scale);
        struct Bar
        {
            i32 Segments;
            f32 Step;
            f32 Length;
            f32 Fraction;
            // -1 for a mirrored bar (negative length): Step, Length and
            // FillLength stay unsigned and the caller lays them out backwards.
            f32 Direction = 1.0f;
            [[nodiscard]] f32 FillLength(i32 index) const;
        };
        Bar LayoutBar(const UIProgressBarComponent& bar, f32 signedLength, f32 scale);
        // An icon cut across the bar's axis (0 horizontal, 1 vertical), keeping the share `from` to `to` of it.
        glm::vec4 IconSpanAlong(int axis, f32 from, f32 to);
        void DrawBar(glm::vec2 position, glm::vec2 size, const UIProgressBarComponent& bar, int entityID, f32 scale);
    } // namespace UIShapes
} // namespace OloEngine
