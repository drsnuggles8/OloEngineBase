#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <optional>

namespace YAML
{
    class Node;
}

namespace OloEngine
{
    enum class UIOutline : u8;
    struct UIPanelComponent;
    struct UIButtonComponent;
    struct UIProgressBarComponent;

    // Shape tokens of one Styles.<name> entry. Missing tokens preserve authored
    // values. Apply to a transient copy so changing themes never edits the scene.
    struct UIShapeStyle
    {
        struct State
        {
            std::optional<glm::vec4> Background;
            std::optional<glm::vec4> Border;
        };
        State Normal, Hover, Pressed, Selected, Disabled;
        std::optional<glm::vec4> Radii, GradientEnd, ShadowColor, Accent;
        std::optional<glm::vec2> ShadowOffset;
        std::optional<f32> BorderWidth, ShadowBlur, SegmentGap, CornerRadius;
        std::optional<i32> Segments;
        std::optional<bool> Pill, Dashed, DisabledDashed;
        // The outline and what is painted on it (UIOutline, docs/guides/ui-shapes.md).
        std::optional<UIOutline> Outline;
        std::optional<f32> OutlineSize, LineWidth, LineInset, Sheen, Depth, Hatch;
        std::optional<glm::vec2> OutlineAngles;
        std::optional<glm::vec4> Line;
        std::optional<bool> Radial;

        [[nodiscard]] static std::optional<UIShapeStyle> Parse(const YAML::Node& style);
        void Apply(UIPanelComponent& panel) const;
        void Apply(UIButtonComponent& button) const;
        void Apply(UIProgressBarComponent& bar) const;
    };
} // namespace OloEngine
