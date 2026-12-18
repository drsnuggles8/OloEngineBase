#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"

#include <glm/glm.hpp>

namespace OloEngine
{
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
        i32 EntityID;
    };
    static_assert(sizeof(UIShapeVertex) == 33 * sizeof(u32));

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
        void Clear()
        {
            m_Vertices.Empty();
        }
        void Reset()
        {
            m_Vertices.Reset();
        }
        void Append(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID);

      private:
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
        void DrawBar(glm::vec2 position, glm::vec2 size, const UIProgressBarComponent& bar, int entityID, f32 scale);
    } // namespace UIShapes
} // namespace OloEngine
