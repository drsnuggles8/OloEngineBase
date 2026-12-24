#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class Font;
    struct UITextComponent;
} // namespace OloEngine

namespace OloEngine::UITextLayout
{
    // DrawString normalizes ascender to descender to one local unit, Y up.
    // The UI's baseline and requested height are already in display pixels.
    [[nodiscard]] inline glm::mat4 GlyphTransform(glm::vec2 baseline, f32 pixelHeight)
    {
        return glm::translate(glm::mat4(1.0f), { baseline.x, baseline.y, 0.0f }) *
               glm::scale(glm::mat4(1.0f), { pixelHeight, -pixelHeight, 1.0f });
    }

    // A font's vertical metrics for text one unit high from ascender to descender.
    struct UnitMetrics
    {
        // What Font::MeasureLine takes as its scale.
        f32 FontScale = 0.0f;
        f32 LineHeight = 0.0f;
        f32 Ascender = 0.0f;
    };
    // None for a font without glyph data or with unusable metrics.
    [[nodiscard]] std::optional<UnitMetrics> MetricsOf(const Font& font);

    // `text` broken into lines no wider than `width`, which has the unit `measure` answers in.
    // Newlines always break. A word wider than a line breaks between characters, never inside a
    // UTF-8 sequence, and a character that does not fit alone still gets its line.
    template<typename Measure>
    [[nodiscard]] TArray<FString> Wrap(std::string_view text, f32 width, const Measure& measure)
    {
        // A box sized from its own text's measurement must hold that text.
        const f32 limit = width + 0.01f + 1e-4f * width;
        const f32 space = measure(std::string_view(" "));
        TArray<FString> lines;
        sizet start = 0;
        while (start <= text.size())
        {
            const sizet newline = text.find('\n', start);
            std::string_view paragraph = text.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
            if (paragraph.ends_with('\r'))
                paragraph.remove_suffix(1);
            std::string line;
            f32 lineWidth = 0.0f;
            sizet at = 0;
            while (at < paragraph.size())
            {
                const sizet end = std::min(paragraph.find(' ', at), paragraph.size());
                std::string_view word = paragraph.substr(at, end - at);
                f32 wordWidth = measure(word);
                if (!line.empty() && lineWidth + space + wordWidth > limit)
                {
                    lines.Add(FString(std::string_view(line)));
                    line.clear();
                    lineWidth = 0.0f;
                }
                while (wordWidth > limit && word.size() > 1)
                {
                    sizet cut = 0;
                    for (sizet i = 1; i <= word.size(); ++i)
                    {
                        if (i < word.size() && (static_cast<u8>(word[i]) & 0xC0u) == 0x80u)
                            continue;
                        if (cut > 0 && measure(word.substr(0, i)) > limit)
                            break;
                        cut = i;
                    }
                    if (cut >= word.size())
                        break;
                    lines.Add(FString(word.substr(0, cut)));
                    word.remove_prefix(cut);
                    wordWidth = measure(word);
                }
                if (!line.empty())
                {
                    line += ' ';
                    lineWidth += space;
                }
                line += word;
                lineWidth += wordWidth;
                at = end + 1;
            }
            lines.Add(FString(std::string_view(line)));
            if (newline == std::string_view::npos)
                break;
            start = newline + 1;
        }
        return lines;
    }

    // The canvas units a label takes at the size the renderer draws it, after the player's UI text
    // scale and minimum size, wrapped at `maxWidth` (0: only at its newlines). {0, 0} for empty
    // text and for a font without glyph data.
    [[nodiscard]] glm::vec2 Measure(const UITextComponent& text, f32 maxWidth);
} // namespace OloEngine::UITextLayout
