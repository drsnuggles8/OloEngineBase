#pragma once

#include "OloEngine/Scene/Components.h"
#include "OloEngine/UI/UIChart.h"
#include "OloEngine/UI/UIRowWindow.h"
#include "OloEngine/UI/UITheme.h"

#include <entt/entity/entity.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>

namespace OloEngine
{
    class Entity;
    class Scene;

    struct UIRecord
    {
        u64 Key = 0;
        u32 Index = 0;
    };

    // No entity, managed object, column or callback is retained here. The
    // order is an index over the publication. Only the window owns labels.
    struct UIDataState
    {
        UIDataComponent Binding;
        u64 Version = 0;
        u64 Locale = 0;
        bool Seen = false;
        bool ScrollView = false;
        std::variant<std::monostate, i32, u32, i64, u64, f32, TArray<u16>> ManagedValue;
        TArray<FString> Columns;
        TArray<UIRecord> Order;
        UIRowWindow Window;
        TArray<UIRecord> Rows;
        TArray<FString> Cells;
        TArray<UIChartQuad> Chart;
        std::optional<u64> Selected;
        std::optional<u64> Hovered;
        // Clip rect in the same display pixels used by layout and input.
        bool Clipped = false;
        glm::vec2 Min{}, Max{};
        // A dropdown list starts below the body and shares its horizontal clip.
        f32 ScrollBottom = 0;
        [[nodiscard]] bool Visible() const
        {
            return Max.x > Min.x && Max.y > Min.y;
        }

        [[nodiscard]] bool Contains(glm::vec2 point) const
        {
            return point.x >= Min.x && point.x < Max.x && point.y >= Min.y && point.y < Max.y;
        }

        bool PointerOver = false;
        bool Dismissed = false;
        std::optional<UIStyle> Style;

        [[nodiscard]] f32 Header() const;
    };

    // At most one tooltip is drawn per scene, even for a long virtual list.
    struct UITooltip
    {
        [[nodiscard]] UITextComponent& Resolve(const std::string& pattern, std::optional<u64> key);

      private:
        FString m_Pattern;
        std::optional<u64> m_Key;
        u64 m_Locale = 0;
        UITextComponent m_Label;
    };

    class UIDataLayer
    {
      public:
        enum class Pass : u8
        {
            Runtime,
            Preview
        };

        // Opt-in measurement by a host. The UI-off arm leaves the compositor
        // and the simulation running. Frame is the GPU timestamp pool's ID.
        struct Sample
        {
            u64 Frame = 0;
            f32 UpdateMs = 0;
            f32 DrawMs = 0;
            u32 Refreshed = 0;
        };
        bool Measure = false;
        bool Enabled = true;
        Sample LastSample;

        // Run after layout so viewport size and canvas scale are current.
        u32 Update(Scene& scene, Pass pass = Pass::Runtime);
        void ProcessInput(Scene& scene, glm::vec2 mouse, bool pressed, bool consumed);
        void Dismiss();
        [[nodiscard]] bool MoveSelection(Entity widget, i32 direction);
        void Clear()
        {
            m_States.clear();
            m_Tooltip.reset();
        }
        [[nodiscard]] sizet Size() const
        {
            return m_States.size();
        }
        [[nodiscard]] const UIDataState* Find(entt::entity id) const;

        void Draw(entt::entity id, const UIResolvedRectComponent& rect) const;
        void DrawTooltip(Scene& scene, glm::vec2 viewport);

      private:
        std::optional<UITooltip> m_Tooltip;
        Pass m_Pass = Pass::Runtime;
        std::unordered_map<entt::entity, UIDataState> m_States;
        glm::vec2 m_Mouse{};
    };
} // namespace OloEngine
