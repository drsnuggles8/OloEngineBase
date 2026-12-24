#include "OloEnginePCH.h"
#include "OloEngine/UI/UITextLayout.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/SlugData.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine::UITextLayout
{
    std::optional<UnitMetrics> MetricsOf(const Font& font)
    {
        const auto* data = font.GetSlugData();
        if (!data)
            return std::nullopt;
        const auto& metrics = data->Metrics;
        const double span = static_cast<double>(metrics.AscenderY) - static_cast<double>(metrics.DescenderY);
        if (!std::isfinite(span) || std::abs(span) < 1e-12 || !std::isfinite(metrics.LineHeight) || std::abs(metrics.LineHeight) < 1e-12f)
            return std::nullopt;
        const double scale = 1.0 / span;
        return UnitMetrics{ static_cast<f32>(scale), static_cast<f32>(scale * metrics.LineHeight), static_cast<f32>(scale * metrics.AscenderY) };
    }

    glm::vec2 Measure(const UITextComponent& text, const f32 maxWidth)
    {
        if (text.m_Text.empty())
            return { 0.0f, 0.0f };
        const Ref<Font> font = text.m_FontAsset ? text.m_FontAsset : Font::GetDefault();
        const auto metrics = font ? MetricsOf(*font) : std::nullopt;
        if (!metrics)
            return { 0.0f, 0.0f };
        const f32 height = Accessibility::ResolveFontSize(text.m_FontSize);
        const auto measure = [&](const std::string_view line)
        {
            return font->MeasureLine(line, metrics->FontScale, text.m_Kerning) * height;
        };
        const f32 limit = std::isfinite(maxWidth) && maxWidth > 0.0f ? maxWidth : std::numeric_limits<f32>::max() * 0.5f;
        const auto lines = Wrap(text.m_Text, limit, measure);
        f32 widest = 0.0f;
        for (const auto& line : lines)
            widest = std::max(widest, measure(line.ToView()));
        const auto count = static_cast<f32>(lines.Num());
        return { widest, count * (metrics->LineHeight * height + text.m_LineSpacing) - text.m_LineSpacing };
    }
} // namespace OloEngine::UITextLayout
