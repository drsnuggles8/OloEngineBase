#include "OloEnginePCH.h"
#include "OloEngine/UI/UIShapeStyle.h"

#include "OloEngine/Scene/Components.h"

#include <array>
#include <cmath>
#include <string_view>
#include <yaml-cpp/yaml.h>

namespace OloEngine
{
    namespace
    {
        bool ReadMetric(const YAML::Node& value, std::optional<f32>& field)
        {
            if (!value)
                return true;
            const auto v = value.as<f32>();
            if (!std::isfinite(v) || v < 0 || v > 4096)
                return false;
            field = v;
            return true;
        }

        template<typename V>
        bool ReadTuple(const YAML::Node& value, std::optional<V>& field, f32 low = 0, f32 high = 1)
        {
            if (!value)
                return true;
            if (!value.IsSequence() || value.size() != V::length())
                return false;
            V result(0);
            for (int i = 0; i < V::length(); ++i)
            {
                result[i] = value[i].as<f32>();
                if (!std::isfinite(result[i]) || result[i] < low || result[i] > high)
                    return false;
            }
            field = result;
            return true;
        }

        // The Outline token's names, in UIOutline order.
        constexpr std::array<std::string_view, 17> kOutlineNames{
            "Rounded", "Notched", "Cut", "ArrowRight", "ArrowLeft", "Pennant", "Triangle", "Diamond", "Ellipse",
            "Arc", "Needle", "Line", "Arched", "Gabled", "Scalloped", "Perforated", "Torn", "Tag"
        };
        static_assert(kOutlineNames.size() == static_cast<sizet>(UIOutline::Tag) + 1);

        bool ReadOutline(const YAML::Node& value, std::optional<UIOutline>& field)
        {
            if (!value)
                return true;
            const auto name = value.as<std::string>();
            for (sizet i = 0; i < kOutlineNames.size(); ++i)
            {
                if (kOutlineNames[i] != name)
                    continue;
                field = static_cast<UIOutline>(i);
                return true;
            }
            return false;
        }

        bool ReadState(const YAML::Node& node, UIShapeStyle::State& state)
        {
            return !node || (node.IsMap() && ReadTuple(node["Background"], state.Background) && ReadTuple(node["Border"], state.Border));
        }

        void ApplyShape(const UIShapeStyle& style, auto& widget)
        {
            widget.m_CornerRadii = style.Radii.value_or(widget.m_CornerRadii);
            widget.m_BorderColor = style.Normal.Border.value_or(widget.m_BorderColor);
            widget.m_BorderWidth = style.BorderWidth.value_or(widget.m_BorderWidth);
            widget.m_DashedBorder = style.Dashed.value_or(widget.m_DashedBorder);
            widget.m_Pill = style.Pill.value_or(widget.m_Pill);
            widget.m_ShadowColor = style.ShadowColor.value_or(widget.m_ShadowColor);
            widget.m_ShadowOffset = style.ShadowOffset.value_or(widget.m_ShadowOffset);
            widget.m_ShadowBlur = style.ShadowBlur.value_or(widget.m_ShadowBlur);
            widget.m_Outline = style.Outline.value_or(widget.m_Outline);
            widget.m_OutlineSize = style.OutlineSize.value_or(widget.m_OutlineSize);
            widget.m_OutlineAngles = style.OutlineAngles.value_or(widget.m_OutlineAngles);
            widget.m_LineColor = style.Line.value_or(widget.m_LineColor);
            widget.m_LineWidth = style.LineWidth.value_or(widget.m_LineWidth);
            widget.m_LineInset = style.LineInset.value_or(widget.m_LineInset);
            widget.m_Sheen = style.Sheen.value_or(widget.m_Sheen);
            widget.m_Depth = style.Depth.value_or(widget.m_Depth);
            widget.m_Hatch = style.Hatch.value_or(widget.m_Hatch);
            widget.m_Radial = style.Radial.value_or(widget.m_Radial);
            if (style.GradientEnd)
            {
                widget.m_Gradient = true;
                widget.m_GradientEnd = *style.GradientEnd;
            }
        }
    } // namespace

    std::optional<UIShapeStyle> UIShapeStyle::Parse(const YAML::Node& node)
    {
        try
        {
            UIShapeStyle style;
            if (!node.IsMap() || !ReadState(node, style.Normal) ||
                !ReadState(node["Hover"], style.Hover) || !ReadState(node["Pressed"], style.Pressed) ||
                !ReadState(node["Selected"], style.Selected) || !ReadState(node["Disabled"], style.Disabled) ||
                !ReadTuple(node["CornerRadii"], style.Radii, 0, 4096) ||
                !ReadMetric(node["BorderWidth"], style.BorderWidth) ||
                !ReadTuple(node["GradientEnd"], style.GradientEnd) ||
                !ReadTuple(node["ShadowOffset"], style.ShadowOffset, -4096, 4096) ||
                !ReadMetric(node["ShadowBlur"], style.ShadowBlur) ||
                !ReadTuple(node["ShadowColor"], style.ShadowColor) ||
                !ReadTuple(node["Accent"], style.Accent) ||
                !ReadMetric(node["SegmentGap"], style.SegmentGap) ||
                !ReadMetric(node["CornerRadius"], style.CornerRadius) ||
                !ReadOutline(node["Outline"], style.Outline) ||
                !ReadMetric(node["OutlineSize"], style.OutlineSize) ||
                !ReadTuple(node["OutlineAngles"], style.OutlineAngles, -3600, 3600) ||
                !ReadTuple(node["Line"], style.Line) ||
                !ReadMetric(node["LineWidth"], style.LineWidth) ||
                !ReadMetric(node["LineInset"], style.LineInset) ||
                !ReadMetric(node["Sheen"], style.Sheen) ||
                !ReadMetric(node["Depth"], style.Depth))
                return std::nullopt;
            if (node["Hatch"])
            {
                // Negative slants the strokes the other way.
                const auto pitch = node["Hatch"].as<f32>();
                if (!std::isfinite(pitch) || std::abs(pitch) > 4096.0f)
                    return std::nullopt;
                style.Hatch = pitch;
            }
            if (node["Radial"])
                style.Radial = node["Radial"].as<bool>();
            if (node["Segments"])
            {
                const auto n = node["Segments"].as<i32>();
                if (n < 1 || n > 256)
                    return std::nullopt;
                style.Segments = n;
            }
            if (node["Pill"])
                style.Pill = node["Pill"].as<bool>();
            if (node["DashedBorder"])
                style.Dashed = node["DashedBorder"].as<bool>();
            if (node["Disabled"] && node["Disabled"]["DashedBorder"])
                style.DisabledDashed = node["Disabled"]["DashedBorder"].as<bool>();
            return style;
        }
        catch (const YAML::Exception&)
        {
            return std::nullopt;
        }
    }

    void UIShapeStyle::Apply(UIPanelComponent& panel) const
    {
        ApplyShape(*this, panel);
        panel.m_BackgroundColor = Normal.Background.value_or(panel.m_BackgroundColor);
    }

    void UIShapeStyle::Apply(UIButtonComponent& button) const
    {
        ApplyShape(*this, button);
        button.m_NormalColor = Normal.Background.value_or(button.m_NormalColor);
        button.m_HoveredColor = Hover.Background.value_or(button.m_HoveredColor);
        button.m_PressedColor = Pressed.Background.value_or(button.m_PressedColor);
        button.m_SelectedColor = Selected.Background.value_or(button.m_SelectedColor);
        button.m_DisabledColor = Disabled.Background.value_or(button.m_DisabledColor);
        button.m_DisabledDashed = DisabledDashed.value_or(button.m_DisabledDashed);
        const State* state = button.m_Selected ? &Selected : &Normal;
        if (!button.m_Interactable || button.m_State == UIButtonState::Disabled)
            state = &Disabled;
        else if (button.m_State == UIButtonState::Pressed)
            state = &Pressed;
        else if (button.m_State == UIButtonState::Hovered)
            state = &Hover;
        button.m_BorderColor = state->Border.value_or(button.m_BorderColor);
    }

    void UIShapeStyle::Apply(UIProgressBarComponent& bar) const
    {
        bar.m_BackgroundColor = Normal.Background.value_or(bar.m_BackgroundColor);
        bar.m_FillColor = Accent.value_or(bar.m_FillColor);
        bar.m_Segments = Segments.value_or(bar.m_Segments);
        bar.m_SegmentGap = SegmentGap.value_or(bar.m_SegmentGap);
        bar.m_CornerRadius = CornerRadius.value_or(bar.m_CornerRadius);
    }
} // namespace OloEngine
