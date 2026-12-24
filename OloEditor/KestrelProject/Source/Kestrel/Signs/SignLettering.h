#pragma once

// The sign painter's letters (#2186): the stroke alphabet of the painted boards
// (GLYPHS in Tools/ArtPipeline/kestrel_scans.py and kestrel_slope_sheets.py), so a
// name the game writes looks like one the art pipeline painted. Capitals only, as
// on those boards. It knows every character of ASCII, every letter of Latin-1 and Latin
// Extended-A, and the Cyrillic and Greek alphabets; the player can type them all into a
// run's name. A letter of any other script is drawn as a question mark.
// CPU only and without state: the same text gives the same strokes everywhere.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <span>
#include <string_view>

namespace Kestrel::Signs
{
    // A brush stroke: consecutive points of one or more polylines, in metres from the
    // field's middle, x to the reader's right and y up.
    struct Segment
    {
        glm::vec2 A{ 0.0f };
        glm::vec2 B{ 0.0f };
    };

    // A text laid out inside a field.
    struct Lettering
    {
        OloEngine::TArray<Segment> Strokes;
        f32 Radius = 0.0f;    // half the brush's width, metres
        f32 CapHeight = 0.0f; // of one line's capitals, metres
        u32 Lines = 0;
        bool Shortened = false; // ends in an ellipsis: not even two lines hold it

        // The painted area, brush included: minimum x and y, maximum x and y.
        [[nodiscard]] glm::vec4 Bounds() const;
    };

    // Lays `text` (UTF-8) out in a field of `size` metres with capitals of `capHeight`.
    // A long text is first narrowed, then smaller, then on two lines (if `maxLines`
    // allows), then shortened with an ellipsis. Empty for a text without a letter.
    [[nodiscard]] Lettering LayOutText(std::string_view text, glm::vec2 size, f32 capHeight, u32 maxLines);

    // Where a mask's texels lie on the field, in metres: texel (x, y)'s middle is
    // Origin + (x + 0.5) * StepX + (y + 0.5) * StepY.
    struct MaskPlacement
    {
        glm::vec2 Origin{ 0.0f };
        glm::vec2 StepX{ 0.0f };
        glm::vec2 StepY{ 0.0f };
    };

    // The paint's coverage of each texel, 0 to 255, row-major, antialiased over one
    // texel. `mask` holds width * height entries; what is painted is only added to.
    void PaintMask(const Lettering& lettering, const MaskPlacement& placement, u32 width, u32 height, std::span<u8> mask);
} // namespace Kestrel::Signs
