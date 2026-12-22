#pragma once

// TrueType files made for a test: one built from contours, and a shipped one with
// every glyph reachable. Both are read by stb_truetype and by OloEngine::Font.

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <stb_image/stb_truetype.h>

#include <algorithm>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace OloEngine::Tests::TrueType
{
    // The codepoint that MapEveryGlyph and BuildFont give glyph 0. Glyph g is at
    // kFirstCodepoint + g, in a private use plane with room for all 65535. Glyph 0 is
    // the "missing glyph", which no codepoint can reach.
    inline constexpr u32 kFirstCodepoint = 0xF0000u;

    // Points of a closed outline, straight lines between them.
    using Contour = std::vector<glm::ivec2>;

    // Whether the glyph has an area to fill, by the font file alone.
    [[nodiscard]] inline bool HasOutline(const stbtt_fontinfo& info, int glyphIndex)
    {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        return glyphIndex != 0 && stbtt_GetGlyphBox(&info, glyphIndex, &x0, &y0, &x1, &y1) != 0 && x1 > x0 && y1 > y0;
    }

    namespace Detail
    {
        inline void Put16(std::vector<u8>& out, i32 value)
        {
            out.push_back(static_cast<u8>(value >> 8));
            out.push_back(static_cast<u8>(value));
        }

        inline void Put32(std::vector<u8>& out, u32 value)
        {
            Put16(out, static_cast<i32>(value >> 16));
            Put16(out, static_cast<i32>(value & 0xFFFFu));
        }

        inline void Set32(std::vector<u8>& out, sizet at, u32 value)
        {
            for (sizet i = 0; i < 4; ++i)
                out[at + i] = static_cast<u8>(value >> (24 - 8 * i));
        }

        // One format 12 group: kFirstCodepoint + g is glyph g.
        [[nodiscard]] inline std::vector<u8> CharacterMap(u32 glyphCount)
        {
            std::vector<u8> table;
            Put16(table, 0);  // version
            Put16(table, 1);  // one encoding record
            Put16(table, 3);  // Microsoft
            Put16(table, 10); // full Unicode
            Put32(table, 12); // offset of the subtable
            Put16(table, 12); // format
            Put16(table, 0);
            Put32(table, 28); // length
            Put32(table, 0);  // language
            Put32(table, 1);  // groups
            Put32(table, kFirstCodepoint);
            Put32(table, kFirstCodepoint + glyphCount - 1);
            Put32(table, 0); // first glyph
            return table;
        }
    } // namespace Detail

    // `font` with its character map replaced, so every glyph can be drawn: also the
    // alternates and components that only a shaper would pick. Empty if it has no map.
    [[nodiscard]] inline std::vector<u8> MapEveryGlyph(std::vector<u8> font)
    {
        stbtt_fontinfo info{};
        if (font.empty() || !stbtt_InitFont(&info, font.data(), 0))
            return {};
        const std::vector<u8> map = Detail::CharacterMap(static_cast<u32>(info.numGlyphs));
        font.resize((font.size() + 3) / 4 * 4, 0);
        const sizet tableCount = (static_cast<sizet>(font[4]) << 8) | font[5];
        for (sizet i = 0; i < tableCount; ++i)
        {
            const sizet record = 12 + 16 * i;
            if (std::string_view(reinterpret_cast<const char*>(&font[record]), 4) == "cmap")
            {
                Detail::Set32(font, record + 8, static_cast<u32>(font.size()));
                Detail::Set32(font, record + 12, static_cast<u32>(map.size()));
                font.insert(font.end(), map.begin(), map.end());
                return font;
            }
        }
        return {};
    }

    // A font of `unitsPerEm` units from baseline to ascender. glyphs[i] is glyph i + 1.
    [[nodiscard]] inline std::vector<u8> BuildFont(std::span<const std::vector<Contour>> glyphs, i32 unitsPerEm)
    {
        using namespace Detail;
        const auto glyphCount = static_cast<u32>(glyphs.size()) + 1;

        std::vector<u8> glyf;
        std::vector<u8> loca;
        Put32(loca, 0); // glyph 0 is empty
        for (const auto& contours : glyphs)
        {
            Put32(loca, static_cast<u32>(glyf.size()));
            std::vector<glm::ivec2> points;
            std::vector<i32> lastPoints;
            for (const Contour& contour : contours)
            {
                points.insert(points.end(), contour.begin(), contour.end());
                lastPoints.push_back(static_cast<i32>(points.size()) - 1);
            }
            glm::ivec2 low = points.front();
            glm::ivec2 high = points.front();
            for (const glm::ivec2& point : points)
            {
                low = glm::min(low, point);
                high = glm::max(high, point);
            }
            Put16(glyf, static_cast<i32>(contours.size()));
            for (const i32 bound : { low.x, low.y, high.x, high.y })
                Put16(glyf, bound);
            for (const i32 last : lastPoints)
                Put16(glyf, last);
            Put16(glyf, 0);                                  // no instructions
            glyf.insert(glyf.end(), points.size(), u8{ 1 }); // on the curve, 16-bit steps
            for (const int axis : { 0, 1 })
            {
                i32 previous = 0;
                for (const glm::ivec2& point : points)
                {
                    Put16(glyf, point[axis] - previous);
                    previous = point[axis];
                }
            }
            glyf.resize((glyf.size() + 3) / 4 * 4, 0);
        }
        Put32(loca, static_cast<u32>(glyf.size()));

        std::vector<u8> head(54, 0);
        head[18] = static_cast<u8>(unitsPerEm >> 8);
        head[19] = static_cast<u8>(unitsPerEm);
        head[51] = 1; // 32-bit glyph offsets
        std::vector<u8> hhea(36, 0);
        hhea[4] = static_cast<u8>(unitsPerEm >> 8); // ascender; the descender is 0
        hhea[5] = static_cast<u8>(unitsPerEm);
        hhea[35] = 1; // one advance width, for all glyphs
        std::vector<u8> hmtx;
        Put16(hmtx, unitsPerEm);
        hmtx.resize(4 + 2 * static_cast<sizet>(glyphCount), 0);
        std::vector<u8> maxp;
        Put32(maxp, 0x00010000u);
        Put16(maxp, static_cast<i32>(glyphCount));

        const std::vector<u8> cmap = CharacterMap(glyphCount);
        const std::pair<std::string_view, const std::vector<u8>*> tables[] = {
            { "cmap", &cmap }, { "glyf", &glyf }, { "head", &head }, { "hhea", &hhea }, { "hmtx", &hmtx }, { "loca", &loca }, { "maxp", &maxp }
        };
        std::vector<u8> font;
        Put32(font, 0x00010000u);
        Put16(font, static_cast<i32>(std::size(tables)));
        font.resize(12, 0);
        u32 offset = 12 + 16 * static_cast<u32>(std::size(tables));
        for (const auto& [tag, table] : tables)
        {
            font.insert(font.end(), tag.begin(), tag.end());
            Put32(font, 0); // checksum, which no reader here looks at
            Put32(font, offset);
            Put32(font, static_cast<u32>(table->size()));
            offset += static_cast<u32>((table->size() + 3) / 4 * 4);
        }
        for (const auto& [tag, table] : tables)
        {
            font.insert(font.end(), table->begin(), table->end());
            font.resize((font.size() + 3) / 4 * 4, 0);
        }
        return font;
    }
} // namespace OloEngine::Tests::TrueType
